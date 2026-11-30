#!/usr/bin/env python3
"""Syntax-check complete C examples in developer docs with arm-none-eabi-gcc when available."""

from __future__ import annotations

import importlib.util
import json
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


def main() -> int:
    if not (FIRMWARE / "rtua.py").is_file() or not (FIRMWARE / "app-profile.json").is_file():
        print("Skipped ARM GCC C example syntax check (firmware build profile not present).")
        return 0
    gcc = find_arm_gcc()
    if gcc is None:
        print("Skipped ARM GCC C example syntax check (arm-none-eabi-gcc not in PATH).")
        return 0

    sys.path.insert(0, str(REPO_ROOT / "tools"))
    import i18n as i18n_tool  # noqa: E402

    profile = json.loads((FIRMWARE / "app-profile.json").read_text(encoding="utf-8"))
    cflags = shlex.split(profile["module_cflags"])

    spec = importlib.util.spec_from_file_location("rtua_doc_chk", FIRMWARE / "rtua.py")
    assert spec and spec.loader
    rtua = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(rtua)

    raw_paths = [str(FIRMWARE)] + rtua.GetCPPPATH(str(REPO_ROOT / "project"), str(RTT_ROOT))
    raw_paths += [
        str(REPO_ROOT / "SiFli-SDK" / p.replace("\\", "/").split("/sifli_sdk/", 1)[1])
        for p in raw_paths
        if "/sifli_sdk/" in p.replace("\\", "/")
    ]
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
            cmd = (
                [str(gcc), "-fsyntax-only"]
                + cflags
                + [f"-D{d}" for d in defines]
                + [f"-I{p}" for p in (incs + base_inc) if Path(p).is_dir()]
                + [str(c_file)]
            )
            res = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
            if res.returncode != 0:
                sys.stderr.write(f"[FAIL] {label}:\n{res.stderr}\n")
                return False
            return True

    pm_c = extract_fenced(DOCS_ROOT / "content/services/power-management.md", "c")
    fa_c = extract_fenced(DOCS_ROOT / "content/development/first-application.md", "c")
    fa_i18n = json.loads((REPO_ROOT / "modules/hello/i18n/strings.json").read_text(encoding="utf-8"))
    ce_c = extract_fenced(DOCS_ROOT / "content/development/code-examples.md", "c")
    ce_json = extract_fenced(DOCS_ROOT / "content/development/code-examples.md", "json")
    ce_i18n = next(json.loads(j) for j in ce_json if "locales" in json.loads(j))
    ai_dir = DOCS_ROOT / "examples/ai_summary"
    ai_i18n = json.loads((ai_dir / "i18n/strings.json").read_text(encoding="utf-8"))
    ai_code = (ai_dir / "app_main.c").read_text(encoding="utf-8")

    units = [
        ("power-management.md (complete example)", pm_c[-1], None, "pmapp", None),
        ("first-application.md (main.c)", fa_c[0], fa_i18n, "demo", None),
        ("code-examples.md (#1 responsive UI)", ce_c[0], ce_i18n, "myapp", None),
        ("code-examples.md (#2 storage_record)", ce_c[1], None, "myapp", None),
        ("code-examples.md (#3 background HTTPS)", ce_c[2], None, "myapp", [REPO_ROOT / "modules/common/http"]),
        ("code-examples.md (#4 epd_checkpoint)", ce_c[3], None, "myapp", None),
        ("docs/examples/ai_summary/app_main.c", ai_code, ai_i18n, "aisum", None),
    ]

    ok = True
    for label, code, tbl, mod, inc in units:
        ok = compile_unit(label, code, i18n_json=tbl, module_name=mod, extra_inc=inc) and ok
    if ok:
        print(f"ARM GCC syntax-checked {len(units)} complete C documentation examples.")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
