"""Unit tests for tools/check_community_sap.py and device C streaming ELF32 preflight.

Covers:
- target matching (present/match, legacy absent, wrong target)
- SHT_REL undefined imports: STB_GLOBAL and STB_WEAK (matching RT-Thread dlelf.c)
- forbidden private memory symbols rejected even if present in exports
- entry symbols: app_main, epd_app_info, background -> epd_app_background
- private codecs/<lib>.so import checks
- parity between pure-Python check_community_sap.py and real C app_package.c
"""
import hashlib
import importlib.util
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools"))

from check_community_sap import verify_sap
from package_app import write_sap

TARGET = "sf32lb57-epd-gyd7n6_hcpu"
BUILD_ID = "a" * 64
EXPORTS = [
    "rt_kprintf",
    "epd_app_alloc",
    "epd_app_free",
    "lv_label_set_text",
    "gui_app_regist_msg_handler_ext",
    "optional_present_weak",
    "epd_memory_credit_commit",  # Must still be rejected by private denylist!
]


def build_synthetic_arm_elf32(defined_symbols=(), imported_symbols=(), load_span=4096):
    """Construct a valid minimal ARM little-endian ELF32 ET_DYN shared object.

    defined_symbols: iterable of (name, st_bind, st_type)
    imported_symbols: iterable of (name, st_bind)  # emitted as SHN_UNDEF + SHT_REL entry
    """
    # String table (.dynstr)
    strtab = bytearray(b"\0")
    str_offsets = {}

    def add_str(s):
        if s not in str_offsets:
            str_offsets[s] = len(strtab)
            strtab.extend(s.encode("utf-8") + b"\0")
        return str_offsets[s]

    # Symbol table (.dynsym): index 0 is STN_UNDEF
    syms = [struct.pack("<IIIBBH", 0, 0, 0, 0, 0, 0)]
    rel_entries = []

    for name, bind, stype in defined_symbols:
        st_info = ((bind & 0xf) << 4) | (stype & 0xf)
        syms.append(struct.pack("<IIIBBH", add_str(name), 0x100, 16, st_info, 0, 1))

    for idx_i, (name, bind) in enumerate(imported_symbols):
        sym_idx = len(syms)
        st_info = ((bind & 0xf) << 4) | 2  # STT_FUNC
        syms.append(struct.pack("<IIIBBH", add_str(name), 0, 0, st_info, 0, 0))  # SHN_UNDEF
        r_info = (sym_idx << 8) | 2  # R_ARM_ABS32
        rel_entries.append(struct.pack("<2I", 0x200 + idx_i * 4, r_info))

    dynsym_bytes = b"".join(syms)
    dynstr_bytes = bytes(strtab)
    rel_bytes = b"".join(rel_entries)

    # Layout:
    # [0..52)      ELF32 header
    # [52..84)     1 x Elf32_Phdr (PT_LOAD, vaddr=0, filesz=64, memsz=load_span)
    # [84..148)    64-byte dummy .text payload
    # [148..)      .dynsym, .dynstr, .rel.dyn, .shstrtab
    # Section header table at end (5 sections: NULL, .text, .dynsym, .dynstr, .rel.dyn)
    text_off = 84
    text_bytes = b"\x00" * 64

    def align4(n):
        return (n + 3) & ~3

    dynsym_off = align4(text_off + len(text_bytes))
    dynstr_off = align4(dynsym_off + len(dynsym_bytes))
    rel_off = align4(dynstr_off + len(dynstr_bytes))
    shoff = align4(rel_off + len(rel_bytes))

    buf = bytearray(shoff)
    # ELF header
    e_ident = b"\x7fELF\x01\x01\x01" + b"\x00" * 9
    struct.pack_into(
        "<16sHHIIIIIHHHHHH",
        buf,
        0,
        e_ident,
        3,       # ET_DYN
        40,      # EM_ARM
        1,       # EV_CURRENT
        0,       # e_entry
        52,      # e_phoff
        shoff,   # e_shoff
        0,       # e_flags
        52,      # e_ehsize
        32,      # e_phentsize
        1,       # e_phnum
        40,      # e_shentsize
        5,       # e_shnum
        0,       # e_shstrndx
    )
    # PT_LOAD segment
    struct.pack_into("<8I", buf, 52, 1, text_off, 0, 0, len(text_bytes), load_span, 5, 4)
    buf[text_off:text_off + len(text_bytes)] = text_bytes
    buf[dynsym_off:dynsym_off + len(dynsym_bytes)] = dynsym_bytes
    buf[dynstr_off:dynstr_off + len(dynstr_bytes)] = dynstr_bytes
    buf[rel_off:rel_off + len(rel_bytes)] = rel_bytes

    # 5 section headers (40 bytes each)
    sections = [
        (0, 0, 0, 0, 0, 0, 0, 0, 0, 0),                              # 0: SHT_NULL
        (0, 1, 6, 0, text_off, len(text_bytes), 0, 0, 4, 0),         # 1: SHT_PROGBITS (.text)
        (0, 11, 2, 0, dynsym_off, len(dynsym_bytes), 3, 1, 4, 16),   # 2: SHT_DYNSYM -> link 3 (.dynstr)
        (0, 3, 2, 0, dynstr_off, len(dynstr_bytes), 0, 0, 1, 0),     # 3: SHT_STRTAB
        (0, 9, 2, 0, rel_off, len(rel_bytes), 2, 1, 4, 8),           # 4: SHT_REL -> link 2 (.dynsym)
    ]
    for sec in sections:
        buf.extend(struct.pack("<10I", *sec))
    return bytes(buf)


def create_package_dir(root_dir, app_id, elf_bytes, *, target=TARGET, background=False, codec_bytes=None):
    pkg = Path(root_dir) / app_id
    pkg.mkdir(parents=True, exist_ok=True)
    files = {f"{app_id}.so": elf_bytes}
    libraries = {}
    if codec_bytes is not None:
        (pkg / "codecs").mkdir(exist_ok=True)
        files["codecs/dec.so"] = codec_bytes
        libraries["dec"] = 4096
    for rel, content in files.items():
        (pkg / rel).write_bytes(content)

    index_lines = [
        f"{hashlib.sha256(files[name]).hexdigest()}  {name}\n"
        for name in sorted(files)
    ]
    index_bytes = "".join(index_lines).encode("utf-8")
    (pkg / "files.sha256").write_bytes(index_bytes)

    manifest = {
        "id": app_id,
        "name": "Demo",
        "package_format": 1,
        "abi": 2,
        "version": 1,
        "data_version": 1,
        "load_bytes": 4096,
        "build_id": BUILD_ID,
        "files_sha256": hashlib.sha256(index_bytes).hexdigest(),
        "settings": False,
        "background": background,
    }
    if target is not None:
        manifest["target"] = target
    if libraries:
        manifest["libraries"] = libraries
    (pkg / "app.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    sap = Path(root_dir) / f"{app_id}.sap"
    write_sap(pkg, sap)
    return pkg, sap


def compile_c_harness(build_dir):
    spec = importlib.util.spec_from_file_location("compiler", ROOT / "tests/reader_prefetch/cache_run.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    cc, env = mod.compiler_environment(None)

    for hdr in (
        "epd_memory.h", "epd_app.h", "storage.h", "storage_internal.h",
        "storage_file.h", "storage_file_internal.h", "app_module.h", "rthw.h",
        "icons/ui_icons.h", "dfs_posix.h", "app_package_io.h", "rtm.h",
        "gui_app_fwk.h", "lvgl.h",
    ):
        p = build_dir / hdr
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("/* host stub */\n", encoding="utf-8")
    (build_dir / "rtthread.h").write_text(
        "#pragma once\n#include <stdlib.h>\n#include <string.h>\n"
        "#define RT_NULL NULL\n#define rt_malloc malloc\n#define rt_free free\n"
        "#define rt_realloc realloc\n#define rt_memcpy memcpy\n#define rt_memset memset\n",
        encoding="utf-8",
    )
    (build_dir / "sha_config.h").write_text("#define MBEDTLS_SHA256_C\n", encoding="utf-8")

    sdk = ROOT / "SiFli-SDK/external"
    exe = build_dir / ("sap_preflight_host.exe" if os.name == "nt" else "sap_preflight_host")
    includes = [
        build_dir,
        ROOT / "src/ui/platform",
        ROOT / "src/platform",
        sdk / "cJSON-1.7.17",
        sdk / "mbedtls_228/mbedtls/include",
    ]
    sources = [
        HERE / "host.c",
        sdk / "cJSON-1.7.17/cJSON.c",
        sdk / "mbedtls_228/mbedtls/library/sha256.c",
        sdk / "mbedtls_228/mbedtls/library/platform_util.c",
    ]
    if Path(cc).stem.lower() == "cl":
        cmd = [
            cc, "/nologo", "/std:c11", "/utf-8", "/W3", "/Od", "/RTC1",
            "/D_CRT_SECURE_NO_WARNINGS", '/DMBEDTLS_CONFIG_FILE="sha_config.h"',
            *(f"/I{p}" for p in includes), *map(str, sources), f"/Fe:{exe}",
        ]
    else:
        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra", '-DMBEDTLS_CONFIG_FILE="sha_config.h"',
            *(f"-I{p}" for p in includes), *map(str, sources), "-o", str(exe),
        ]
    subprocess.run(cmd, cwd=build_dir, env=env, check=True, timeout=60)
    return exe, env


def run_c(exe, env, mode, pkg_dir, app_id):
    out = subprocess.check_output(
        [str(exe), mode, Path(pkg_dir).as_posix(), app_id], env=env, text=True, timeout=15
    ).strip()
    kv = dict(part.split("=", 1) for part in out.split())
    return int(kv["status"]), kv.get("missing", "")


def main():
    STB_LOCAL, STB_GLOBAL, STB_WEAK = 0, 1, 2
    STT_OBJECT, STT_FUNC = 1, 2
    STD_ENTRIES = [("app_main", STB_GLOBAL, STT_FUNC), ("epd_app_info", STB_GLOBAL, STT_OBJECT)]

    # app_package_status_t enum values from src/ui/platform/app_package.h
    APP_PACKAGE_OK = 0
    APP_PACKAGE_WRONG_TARGET = 7
    APP_PACKAGE_MISSING_IMPORT = 8

    with tempfile.TemporaryDirectory(prefix="sap-preflight-") as tmp:
        work = Path(tmp)
        exports_json = work / "exports.json"
        exports_json.write_text(json.dumps({"exports": EXPORTS}), encoding="utf-8")
        c_exe, c_env = compile_c_harness(work / "build")

        # 1. Valid package (with target + resolved STB_GLOBAL + resolved STB_WEAK + STB_LOCAL undef ignored)
        valid_elf = build_synthetic_arm_elf32(
            defined_symbols=STD_ENTRIES,
            imported_symbols=[
                ("rt_kprintf", STB_GLOBAL),
                ("optional_present_weak", STB_WEAK),
                ("local_ignored", STB_LOCAL),
            ],
        )
        pkg, sap = create_package_dir(work / "c1", "demo", valid_elf, target=TARGET)
        rep = verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
        assert rep["status"] == "ok" and rep["target"] == TARGET, rep
        assert run_c(c_exe, c_env, "verify", pkg, "demo")[0] == APP_PACKAGE_OK
        assert run_c(c_exe, c_env, "imports", pkg, "demo") == (APP_PACKAGE_OK, "")
        print("PASS valid package (target + STB_GLOBAL + resolved STB_WEAK + STB_LOCAL)")

        # 2. Legacy package without target field (backward compatible)
        pkg, sap = create_package_dir(work / "c2", "demo", valid_elf, target=None)
        rep = verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
        assert rep["status"] == "ok" and rep["target"] == ""
        assert run_c(c_exe, c_env, "verify", pkg, "demo")[0] == APP_PACKAGE_OK
        print("PASS legacy package without target accepted")

        # 3. Wrong target rejected by both Python and C
        pkg, sap = create_package_dir(work / "c3", "demo", valid_elf, target="sf32lb52-lcd_hcpu")
        try:
            verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
            raise AssertionError("Expected wrong target to fail in check_community_sap")
        except ValueError as err:
            assert "Target mismatch" in str(err), err
        assert run_c(c_exe, c_env, "verify", pkg, "demo")[0] == APP_PACKAGE_WRONG_TARGET
        print("PASS wrong target rejected (Python + C parity)")

        # 4. Unresolved STB_GLOBAL import rejected with exact symbol name
        bad_global = build_synthetic_arm_elf32(
            defined_symbols=STD_ENTRIES,
            imported_symbols=[("rt_kprintf", STB_GLOBAL), ("missing_global_api", STB_GLOBAL)],
        )
        pkg, sap = create_package_dir(work / "c4", "demo", bad_global)
        try:
            verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
            raise AssertionError("Expected missing STB_GLOBAL to fail")
        except ValueError as err:
            assert "missing_global_api" in str(err), err
        assert run_c(c_exe, c_env, "imports", pkg, "demo") == (APP_PACKAGE_MISSING_IMPORT, "missing_global_api")
        print("PASS missing STB_GLOBAL import rejected (Python + C parity)")

        # 5. Unresolved STB_WEAK import MUST be rejected (matching RT-Thread dlelf.c!)
        bad_weak = build_synthetic_arm_elf32(
            defined_symbols=STD_ENTRIES,
            imported_symbols=[("rt_kprintf", STB_GLOBAL), ("missing_weak_hook", STB_WEAK)],
        )
        pkg, sap = create_package_dir(work / "c5", "demo", bad_weak)
        try:
            verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
            raise AssertionError("Expected unresolved STB_WEAK to fail")
        except ValueError as err:
            assert "missing_weak_hook" in str(err), err
        assert run_c(c_exe, c_env, "imports", pkg, "demo") == (APP_PACKAGE_MISSING_IMPORT, "missing_weak_hook")
        print("PASS missing STB_WEAK import rejected matching dlelf.c (Python + C parity)")

        # 6. Forbidden private memory import rejected even though listed in exports!
        priv_elf = build_synthetic_arm_elf32(
            defined_symbols=STD_ENTRIES,
            imported_symbols=[("epd_memory_credit_commit", STB_GLOBAL)],
        )
        pkg, sap = create_package_dir(work / "c6", "demo", priv_elf)
        try:
            verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
            raise AssertionError("Expected forbidden private import to fail")
        except ValueError as err:
            assert "forbidden private imports" in str(err) and "epd_memory_credit_commit" in str(err), err
        assert run_c(c_exe, c_env, "imports", pkg, "demo") == (APP_PACKAGE_MISSING_IMPORT, "epd_memory_credit_commit")
        print("PASS forbidden private memory symbol rejected (Python + C parity)")

        # 7. Missing app_main / missing epd_app_background when background=true
        no_bg = build_synthetic_arm_elf32(defined_symbols=STD_ENTRIES, imported_symbols=[("rt_kprintf", STB_GLOBAL)])
        pkg, sap = create_package_dir(work / "c7", "demo", no_bg, background=True)
        try:
            verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
            raise AssertionError("Expected missing epd_app_background to fail")
        except ValueError as err:
            assert "epd_app_background" in str(err), err
        assert run_c(c_exe, c_env, "imports", pkg, "demo") == (APP_PACKAGE_MISSING_IMPORT, "epd_app_background")

        with_bg = build_synthetic_arm_elf32(
            defined_symbols=STD_ENTRIES + [("epd_app_background", STB_GLOBAL, STT_OBJECT)],
            imported_symbols=[("rt_kprintf", STB_GLOBAL)],
        )
        pkg, sap = create_package_dir(work / "c7b", "demo", with_bg, background=True)
        assert verify_sap(sap, exports_path=exports_json, expected_target=TARGET)["status"] == "ok"
        assert run_c(c_exe, c_env, "imports", pkg, "demo") == (APP_PACKAGE_OK, "")
        print("PASS background=true requires epd_app_background (Python + C parity)")

        # 8. Private codec library missing import rejected
        bad_codec = build_synthetic_arm_elf32(
            defined_symbols=[],
            imported_symbols=[("missing_codec_sym", STB_WEAK)],
        )
        pkg, sap = create_package_dir(work / "c8", "demo", valid_elf, codec_bytes=bad_codec)
        try:
            verify_sap(sap, exports_path=exports_json, expected_target=TARGET)
            raise AssertionError("Expected codec missing import to fail")
        except ValueError as err:
            assert "codecs/dec.so" in str(err) and "missing_codec_sym" in str(err), err
        assert run_c(c_exe, c_env, "imports", pkg, "demo") == (APP_PACKAGE_MISSING_IMPORT, "missing_codec_sym")
        print("PASS private codecs/*.so missing STB_WEAK import rejected (Python + C parity)")

    print("All SAP preflight (Python + C streaming ELF32) unit tests passed.")


if __name__ == "__main__":
    main()
