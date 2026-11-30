"""Zero-key protocol regression for AI SSE/protocol, Speech JSON, and ai_summary template."""
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True


def verify_ai_summary_template():
    """Verify docs/examples/ai_summary has zero embedded credentials and proper revision/cancel guards."""
    app_dir = ROOT / "docs/examples/ai_summary"
    src = (app_dir / "app_main.c").read_text(encoding="utf-8")
    manifest = json.loads((app_dir / "app.json").read_text(encoding="utf-8"))
    assert manifest["id"] == "aisum" and manifest["background"] is True, manifest
    # Zero hardcoded keys or secrets
    for forbidden in ("sk-", "Bearer ", "api_key", "API_KEY", "Authorization:"):
        assert forbidden not in src, f"Unexpected secret marker {forbidden!r} in ai_summary/app_main.c"
    # Revision-checked coalesced UI refresh & cancellation & TTS lease cleanup
    for required in (
        "epd_ai_select_service",
        "epd_ai_profile_list",
        "epd_ai_request_measure",
        "epd_ai_perform",
        "epd_ai_cancel",
        "epd_service_on_stop",
        "epd_service_ui_request",
        "epd_service_publish_summary",
        "rendered_revision != s->revision",
        "epd_speech_capability",
        "epd_speech_stop",
    ):
        assert required in src, f"Missing expected pattern {required!r} in ai_summary/app_main.c"
    print("PASS ai_summary template: zero keys, revision-guarded coalesced UI, cancel & TTS guards")


def main():
    verify_ai_summary_template()

    spec = importlib.util.spec_from_file_location("compiler", ROOT / "tests/reader_prefetch/cache_run.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    cc, env = mod.compiler_environment(None)

    with tempfile.TemporaryDirectory(prefix="ai-speech-proto-") as tmp:
        build = Path(tmp)
        (build / "rtthread.h").write_text(
            "#pragma once\n"
            "#include <stdbool.h>\n"
            "#include <stdint.h>\n"
            "#define RT_EOK 0\n"
            "#define RT_IPC_FLAG_PRIO 1\n"
            "#define RT_WAITING_FOREVER (-1)\n"
            "#define RT_NULL NULL\n"
            "typedef int rt_err_t;\n"
            "typedef int rt_base_t;\n"
            "typedef int *rt_thread_t;\n"
            "struct rt_mutex { bool held; };\n"
            "typedef struct rt_mutex *rt_mutex_t;\n"
            "rt_thread_t rt_thread_self(void);\n"
            "rt_err_t rt_mutex_init(rt_mutex_t m, const char *name, uint8_t flag);\n"
            "rt_err_t rt_mutex_take(rt_mutex_t m, int32_t timeout);\n"
            "rt_err_t rt_mutex_release(rt_mutex_t m);\n",
            encoding="utf-8",
        )
        (build / "rthw.h").write_text(
            "#pragma once\n"
            "#include \"rtthread.h\"\n"
            "rt_base_t rt_hw_interrupt_disable(void);\n"
            "void rt_hw_interrupt_enable(rt_base_t level);\n",
            encoding="utf-8",
        )
        includes = [
            build,
            ROOT / "src/platform",
            ROOT / "src/services/ai",
            ROOT / "src/services/speech",
            ROOT / "src/services/speech/providers",
        ]
        sources = [
            HERE / "host.c",
            ROOT / "src/services/ai/ai_sse.c",
            ROOT / "src/services/ai/ai_json.c",
            ROOT / "src/services/ai/ai_protocol.c",
            ROOT / "src/services/ai/private/ai_cjson.c",
            ROOT / "src/services/speech/providers/speech_json.c",
        ]
        exe = build / ("ai_speech_proto.exe" if os.name == "nt" else "ai_speech_proto")
        if Path(cc).stem.lower() == "cl":
            cmd = [
                cc, "/nologo", "/std:c11", "/utf-8", "/W3", "/Od", "/RTC1",
                "/D_CRT_SECURE_NO_WARNINGS",
                *(f"/I{p}" for p in includes), *map(str, sources), f"/Fe:{exe}",
            ]
        else:
            cmd = [
                cc, "-std=c11", "-Wall", "-Wextra",
                *(f"-I{p}" for p in includes), *map(str, sources), "-lm", "-o", str(exe),
            ]
        subprocess.run(cmd, cwd=build, env=env, check=True, timeout=60)
        subprocess.run([str(exe)], cwd=build, env=env, check=True, timeout=15)


if __name__ == "__main__":
    main()
