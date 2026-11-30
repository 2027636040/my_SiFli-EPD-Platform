"""Direct-compile unit tests for modules/board/board_model.c and tools/preview_board.py parity."""
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BOARD = ROOT / "modules/board"
CJSON = ROOT / "SiFli-SDK/external/cJSON-1.7.17"
sys.dont_write_bytecode = True


def main():
    spec = importlib.util.spec_from_file_location("compiler", ROOT / "tests/reader_prefetch/cache_run.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    cc, env = mod.compiler_environment(None)

    templates = sorted((BOARD / "res").rglob("*.json"))
    assert templates, "Expected shipped board JSON templates under modules/board/res"

    with tempfile.TemporaryDirectory(prefix="board-model-test-") as tmp:
        build = Path(tmp)
        exe = build / ("board_model_test.exe" if os.name == "nt" else "board_model_test")
        includes = [BOARD, CJSON, BOARD / "host/include"]
        sources = [HERE / "host.c", BOARD / "board_model.c", CJSON / "cJSON.c"]
        if Path(cc).stem.lower() == "cl":
            cmd = [
                cc, "/nologo", "/std:c11", "/utf-8", "/W4", "/WX", "/Od", "/RTC1",
                "/D_CRT_SECURE_NO_WARNINGS", "/DCJSON_HIDE_SYMBOLS",
                *(f"/I{p}" for p in includes), *map(str, sources), f"/Fe:{exe}",
            ]
        else:
            cmd = [
                cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-DCJSON_HIDE_SYMBOLS",
                *(f"-I{p}" for p in includes), *map(str, sources), "-lm", "-o", str(exe),
            ]
        subprocess.run(cmd, cwd=build, env=env, check=True, timeout=60)
        subprocess.run([str(exe), *map(str, templates)], cwd=build, env=env, check=True, timeout=15)

        # Verify preview_board.py same-source C preview & import -> export -> re-import layout equivalence
        sys.path.insert(0, str(ROOT / "tools"))
        import preview_board

        preview_exe = preview_board.build_host(build / "preview", cc=cc) if False else None
        # preview_board.build_host runs without vcvars env unless PATH has cc; pass env via subprocess
        for tpl in templates:
            svg_out = build / (tpl.stem + ".svg")
            subprocess.run(
                [sys.executable, str(ROOT / "tools/preview_board.py"), str(tpl), "--cc", cc, "--output", str(svg_out)],
                cwd=ROOT, env=env, check=True, timeout=30,
            )
            svg_text = svg_out.read_text(encoding="utf-8")
            assert svg_text.startswith("<svg ") and "</svg>" in svg_text, tpl

            # Canonical re-export -> re-import produces identical SVG layout
            reexported = build / (tpl.stem + "_reexport.json")
            reexported.write_text(json.dumps(json.loads(tpl.read_text(encoding="utf-8")), ensure_ascii=False, indent=2), encoding="utf-8")
            svg_out2 = build / (tpl.stem + "_reexport.svg")
            subprocess.run(
                [sys.executable, str(ROOT / "tools/preview_board.py"), str(reexported), "--cc", cc, "--output", str(svg_out2)],
                cwd=ROOT, env=env, check=True, timeout=30,
            )
            assert svg_out2.read_text(encoding="utf-8") == svg_text, f"Roundtrip SVG mismatch for {tpl.name}"
        print(f"PASS preview_board.py same-source SVG & import/export equivalence ({len(templates)} templates)")


if __name__ == "__main__":
    main()
