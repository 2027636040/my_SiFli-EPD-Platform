#!/usr/bin/env python3
"""Syntax-check complete zh + en C examples in developer docs with arm-none-eabi-gcc.
Supports both local project/build_* firmware artifacts and tracked docs/data/ci-hcpu-compile-profile.json.
When DOCS_REQUIRE_C_CHECK=1 (release CI), missing compiler, SiFli-SDK, or profile fails with exit code 1."""

from __future__ import annotations

import importlib.util
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

DOCS_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = DOCS_ROOT.parent
FIRMWARE = REPO_ROOT / "project/build_sf32lb57-epd-gyd7n6_hcpu"
CI_PROFILE_JSON = DOCS_ROOT / "data/ci-hcpu-compile-profile.json"
RTT_ROOT = REPO_ROOT / "SiFli-SDK/rtos/rtthread"


def find_arm_gcc() -> Path | None:
    found = shutil.which("arm-none-eabi-gcc")
    if found:
        return Path(found)
    for root in (Path.home() / ".sifli", Path("C:/sifli"), Path("D:/sifli")):
        try:
            if root.is_dir():
                matches = sorted(root.rglob("arm-none-eabi-gcc*"))
                exes = [m for m in matches if m.is_file() and m.name in ("arm-none-eabi-gcc", "arm-none-eabi-gcc.exe")]
                if exes:
                    return exes[-1]
        except OSError:
            continue
    return None


def extract_fenced(md_path: Path, lang: str) -> list[str]:
    text = md_path.read_text(encoding="utf-8")
    pattern = re.compile(rf"```{lang}\r?\n([\s\S]*?)```")
    return [m.group(1) for m in pattern.finditer(text)]


def resolve_virtual_path(raw: str) -> str:
    norm = raw.replace("\\", "/")
    if norm.startswith("/sifli-sdk/"):
        return str(REPO_ROOT / "SiFli-SDK" / norm[len("/sifli-sdk/"):])
    if norm.startswith("/repo/"):
        return str(REPO_ROOT / norm[len("/repo/"):])
    if "/sifli_sdk/" in norm:
        return str(REPO_ROOT / "SiFli-SDK" / norm.split("/sifli_sdk/", 1)[1])
    return raw


def adapt_cflags_for_compiler(gcc: Path, cflags: list[str]) -> list[str]:
    probe = subprocess.run(
        [str(gcc), *cflags, "-fsyntax-only", "-x", "c", "-"],
        input="int epd_probe;\n",
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if probe.returncode == 0:
        return cflags
    fallback = [
        "-march=armv8-m.main+dsp+fp" if tok.startswith("-march=armv8-m.main") else tok
        for tok in cflags
    ]
    return fallback


def main() -> int:
    strict = os.environ.get("DOCS_REQUIRE_C_CHECK") == "1"
    has_live_fw = (FIRMWARE / "rtua.py").is_file() and (FIRMWARE / "app-profile.json").is_file()
    has_ci_profile = CI_PROFILE_JSON.is_file()

    if not has_live_fw and not has_ci_profile:
        msg = "Firmware build profile and docs/data/ci-hcpu-compile-profile.json are both absent."
        if strict:
            sys.stderr.write(f"[FAIL] {msg}\n")
            return 1
        print(f"Skipped ARM GCC C example syntax check ({msg})")
        return 0

    gcc = find_arm_gcc()
    if gcc is None:
        msg = "arm-none-eabi-gcc not found in PATH."
        if strict:
            sys.stderr.write(f"[FAIL] {msg}\n")
            return 1
        print(f"Skipped ARM GCC C example syntax check ({msg})")
        return 0

    if not RTT_ROOT.is_dir():
        msg = f"SiFli-SDK submodule headers not found at {RTT_ROOT}."
        if strict:
            sys.stderr.write(f"[FAIL] {msg}\n")
            return 1
        print(f"Skipped ARM GCC C example syntax check ({msg})")
        return 0

    sys.path.insert(0, str(REPO_ROOT / "tools"))
    import i18n as i18n_tool  # noqa: E402

    with tempfile.TemporaryDirectory(prefix="epd-c-check-fw-") as fw_tmp_str:
        if has_live_fw:
            fw_dir = FIRMWARE
            profile = json.loads((FIRMWARE / "app-profile.json").read_text(encoding="utf-8"))
            rtua_path = FIRMWARE / "rtua.py"
        else:
            fw_dir = Path(fw_tmp_str)
            ci_prof = json.loads(CI_PROFILE_JSON.read_text(encoding="utf-8"))
            profile = {"module_cflags": ci_prof["module_cflags"]}
            for h_name, h_body in ci_prof.get("generated_headers", {}).items():
                (fw_dir / h_name).write_text(h_body, encoding="utf-8")
            rtua_path = fw_dir / "rtua.py"
            rtua_path.write_text(ci_prof["rtua_py"], encoding="utf-8")

        cflags = adapt_cflags_for_compiler(gcc, shlex.split(profile["module_cflags"]))

        spec = importlib.util.spec_from_file_location("rtua_doc_chk", rtua_path)
        assert spec and spec.loader
        rtua = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(rtua)

        raw_paths = [str(fw_dir)] + [
            resolve_virtual_path(p)
            for p in rtua.GetCPPPATH(str(fw_dir), str(RTT_ROOT))
        ]
        for repo_sub in (
            "src", "src/platform", "src/services", "src/services/net",
            "src/ui", "src/ui/platform", "src/ui/apps",
            "components/compute/include", "boards/sf32lb57-epd-gyd7n6",
        ):
            cand = REPO_ROOT / repo_sub
            if cand.is_dir():
                raw_paths.append(str(cand))
        base_inc = i18n_tool.without_platform_tables(list(dict.fromkeys(raw_paths)))

        defines = ["BUILD_DLMODULE", "HAVE_CCONFIG_H", "_REENT_SMALL"]
        for d in rtua.GetCPPDEFINES() or []:
            if isinstance(d, (tuple, list)):
                if d[0] != "DEFAULT_LANG":
                    defines.append(f"{d[0]}={d[1]}" if len(d) > 1 and d[1] is not None else d[0])
            elif d.split("=")[0] != "DEFAULT_LANG":
                defines.append(d)

        def compile_unit(label: str, code: str, i18n_json=None, module_name: str = "demo", extra_inc=None) -> bool:
            with tempfile.TemporaryDirectory() as tmp:
                tmpdir = Path(tmp)
                incs = [str(p) for p in (extra_inc or [])]
                if i18n_json is not None:
                    src_json = tmpdir / "strings.json"
                    src_json.write_text(json.dumps(i18n_json, ensure_ascii=False, indent=2), encoding="utf-8")
                    out_i18n = tmpdir / "i18n"
                    i18n_tool.generate([src_json], out_i18n, "zh_cn", module_name=module_name)
                    incs.insert(0, str(out_i18n))
                c_file = tmpdir / "snippet.c"
                c_file.write_text(code, encoding="utf-8")
                rsp_file = tmpdir / "flags.rsp"
                flag_lines = []
                for tok in [*cflags, *(f"-D{d}" for d in defines), *(f"-I{Path(p).as_posix()}" for p in (incs + base_inc) if Path(p).is_dir())]:
                    esc = tok.replace("\\", "\\\\").replace('"', '\\"')
                    flag_lines.append(f'"{esc}"')
                rsp_file.write_text("\n".join(flag_lines) + "\n", encoding="utf-8")
                cmd = [str(gcc), "-fsyntax-only", f"@{rsp_file.as_posix()}", str(c_file)]
                res = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
                if res.returncode != 0:
                    sys.stderr.write(f"[FAIL] {label}:\n{res.stderr}\n")
                    return False
                return True

        fa_i18n = json.loads((DOCS_ROOT / "examples/managed_app/i18n/strings.json").read_text(encoding="utf-8"))
        units = []
        for locale, content_dir in (("zh", "content"), ("en", "content-en")):
            root = DOCS_ROOT / content_dir
            pm_c = extract_fenced(root / "services/power-management.md", "c")
            fa_c = extract_fenced(root / "development/first-application.md", "c")
            ce_c = extract_fenced(root / "development/code-examples.md", "c")
            ce_json = extract_fenced(root / "development/code-examples.md", "json")
            ce_i18n = next(json.loads(j) for j in ce_json if "locales" in json.loads(j))
            units.extend([
                (f"[{locale}] power-management.md (complete example)", pm_c[-1], None, "pmapp", None),
                (f"[{locale}] first-application.md (main.c)", fa_c[0], fa_i18n, "demo", None),
                (f"[{locale}] code-examples.md (#1 responsive UI)", ce_c[0], ce_i18n, "myapp", None),
                (f"[{locale}] code-examples.md (#2 storage_record)", ce_c[1], None, "myapp", None),
                (f"[{locale}] code-examples.md (#3 background HTTPS)", ce_c[2], None, "myapp", [REPO_ROOT / "modules/common/http"]),
                (f"[{locale}] code-examples.md (#4 epd_checkpoint)", ce_c[3], None, "myapp", None),
            ])

        ai_dir = DOCS_ROOT / "examples/ai_summary"
        ai_i18n = json.loads((ai_dir / "i18n/strings.json").read_text(encoding="utf-8"))
        ai_code = (ai_dir / "app_main.c").read_text(encoding="utf-8")
        units.append(("docs/examples/ai_summary/app_main.c", ai_code, ai_i18n, "aisum", None))

        ok = True
        for label, code, tbl, mod, inc in units:
            ok = compile_unit(label, code, i18n_json=tbl, module_name=mod, extra_inc=inc) and ok
        if ok:
            print(f"ARM GCC syntax-checked {len(units)} complete C documentation examples (zh + en).")
        return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
