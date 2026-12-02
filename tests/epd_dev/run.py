"""Lightweight host unit tests for tools/epd_dev.py (sanitized diag, static validation, init, PortalClient)."""
import argparse
import http.server
import io
import json
import sys
import tempfile
import threading
import unittest
from contextlib import redirect_stdout
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools"))

import build_app_sdk
import epd_dev
from package_app import write_sap


class SanitizeDiagTests(unittest.TestCase):
    def test_strips_nested_credentials_and_preserves_diagnostics(self):
        raw = {
            "build_id": "deadbeef" * 8,
            "target": "sf32lb57-epd-gyd7n6_hcpu",
            "password": "secret-pw",
            "wifi_psk": "my-wifi-key",
            "nested": {
                "csrf_token": "tok123",
                "api_key": "sk-12345",
                "Cookie": "epd_session=abc",
                "authorization": "Bearer xyz",
                "auth_header": "Basic 123",
                "credential_blob": "nope",
                "reason_code": "missing_import",
                "missing_symbol": "foo_bar",
            },
            "items": [
                {"id": "demo", "client_secret": "dropme", "version": 2},
                {"apikey": "drop2", "volume": "sd"},
            ],
        }
        cleaned = epd_dev.sanitize_diag(raw)
        serialized = json.dumps(cleaned)
        for leaked in ("secret-pw", "my-wifi-key", "tok123", "sk-12345", "epd_session", "Bearer", "Basic", "dropme", "drop2", "nope"):
            self.assertNotIn(leaked, serialized)
        self.assertEqual(cleaned["build_id"], "deadbeef" * 8)
        self.assertEqual(cleaned["nested"]["reason_code"], "missing_import")
        self.assertEqual(cleaned["nested"]["missing_symbol"], "foo_bar")
        self.assertEqual(cleaned["items"][0], {"id": "demo", "version": 2})
        self.assertEqual(cleaned["items"][1], {"volume": "sd"})


class StaticValidationAndInitTests(unittest.TestCase):
    def test_validate_existing_repo_projects(self):
        for rel in ("docs/examples/managed_app", "docs/examples/ai_summary", "modules/hello", "modules/board"):
            manifest = epd_dev.validate_project_static(ROOT / rel)
            self.assertIn("id", manifest)

    def test_rejects_invalid_id_and_missing_exports(self):
        with tempfile.TemporaryDirectory(prefix="epd-dev-bad-") as tmp:
            d = Path(tmp)
            (d / "app.json").write_text(json.dumps({"id": "TOO_LONG_ID", "name": "Bad"}), encoding="utf-8")
            (d / "exports.map").write_text("{\n  global: app_main;\n};\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                epd_dev.validate_project_static(d)

            (d / "app.json").write_text(json.dumps({"id": "ok1", "name": "Ok"}), encoding="utf-8")
            (d / "exports.map").unlink()
            with self.assertRaises(FileNotFoundError):
                epd_dev.validate_project_static(d)

    def test_init_templates_in_space_path_and_rewrite_ids(self):
        with tempfile.TemporaryDirectory(prefix="epd dev space ") as tmp:
            for reserved in ("files", "portal", "settings", "all", "none"):
                with self.assertRaises(ValueError):
                    epd_dev.cmd_init(argparse.Namespace(
                        id=reserved, dir=str(Path(tmp) / reserved), template="hello", name="Bad", sdk=str(ROOT),
                    ))
            for template, new_id in (("hello", "myhel"), ("cfgdemo", "mycfg"), ("managed", "mymgd"), ("ai", "myai1")):
                dst = Path(tmp) / f"dir with space {new_id}"
                buf = io.StringIO()
                with redirect_stdout(buf):
                    epd_dev.cmd_init(argparse.Namespace(
                        id=new_id, dir=str(dst), template=template, name=f"Name {new_id}", sdk=str(ROOT),
                    ))
                result = json.loads(buf.getvalue())
                self.assertEqual(result["id"], new_id)
                manifest = epd_dev.validate_project_static(dst)
                self.assertEqual(manifest["id"], new_id)
                self.assertEqual(manifest["name"], f"Name {new_id}")
                sources = "\n".join(p.read_text(encoding="utf-8") for p in dst.rglob("*.[ch]"))
                self.assertIn(new_id, sources)

    def test_sdk_rtua_sanitization_and_ptab_fs_mib(self):
        raw_rtua = '''def GetCPPPATH(cwd, rt_root):
    CPPPATH = [
        "D:/program/EPD-Platform/SiFli-EPD-Platform/project/build_sf32lb57-epd-gyd7n6_hcpu",
        "D:/program/EPD-Platform/SiFli-EPD-Platform/src/ui/platform",
        "D:/program/EPD-Platform/SiFli-SDK/rtos/rtthread/include",
        "D:/program/EPD-Platform/SiFli-SDK/middleware/lvgl/lvgl_v9",
        "C:/Users/alice/private/dir",
    ]
    return CPPPATH
'''
        cleaned = build_app_sdk.sanitize_rtua_py(raw_rtua)
        self.assertNotIn("D:/program", cleaned)
        self.assertNotIn("C:/Users", cleaned)
        self.assertIn('"/sifli-sdk/rtos/rtthread/include"', cleaned)
        self.assertIn('"/sifli-sdk/middleware/lvgl/lvgl_v9"', cleaned)
        self.assertIn("epd_audio_control_alloc.h", build_app_sdk.EXCLUDED_HEADER_NAMES)
        fw_dir = ROOT / "project/build_sf32lb57-epd-gyd7n6_hcpu"
        if (fw_dir / "ptab.h").is_file():
            self.assertEqual(build_app_sdk.read_flash_fs_mib(fw_dir), "4.375")
        with tempfile.TemporaryDirectory(prefix="epd-ptab-test-") as tmp:
            td = Path(tmp)
            (td / "ptab.h").write_text("#define FS_REGION_SIZE                                     (0x00500000)\n", encoding="utf-8")
            self.assertEqual(build_app_sdk.read_flash_fs_mib(td), "5")
            (td / "ptab.h").write_text("/* broken ptab without macro */\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                build_app_sdk.read_flash_fs_mib(td, board="nonexistent-board")


class MockPortalServerTests(unittest.TestCase):
    def _make_sap(self, folder, app_id="demo", version=2, target="sf32lb57-epd-gyd7n6_hcpu"):
        pkg = Path(folder) / "pkg"
        pkg.mkdir(parents=True, exist_ok=True)
        payload = b"dummy-payload"
        (pkg / f"{app_id}.so").write_bytes(payload)
        import hashlib
        idx = f"{hashlib.sha256(payload).hexdigest()}  {app_id}.so\n".encode("utf-8")
        (pkg / "files.sha256").write_bytes(idx)
        manifest = {
            "id": app_id, "name": "Demo", "package_format": 1, "abi": 2,
            "version": version, "data_version": 1, "load_bytes": 4096,
            "target": target, "build_id": "a" * 64,
            "files_sha256": hashlib.sha256(idx).hexdigest(),
            "settings": False, "background": False,
        }
        (pkg / "app.json").write_text(json.dumps(manifest), encoding="utf-8")
        sap = Path(folder) / f"{app_id}.sap"
        write_sap(pkg, sap)
        return sap

    def test_portal_push_and_sanitized_diag(self):
        state = {
            "poll_count": 0,
            "poll_mode": "done",
            "seen_origin": None,
            "seen_csrf": None,
            "seen_cookie": None,
        }

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):
                pass

            def _send(self, code, obj, headers=None):
                body = json.dumps(obj).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                for k, v in (headers or {}).items():
                    self.send_header(k, v)
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                self.rfile.read(length)
                self._send(200, {"csrf": "csrf-xyz", "ok": True},
                           {"Set-Cookie": "epd_session=sess123; HttpOnly"})

            def do_GET(self):
                if self.path == "/api/info":
                    self._send(200, {
                        "target": "sf32lb57-epd-gyd7n6_hcpu",
                        "build_id": "b" * 64,
                        "password": "MUST-NOT-APPEAR",
                        "api_key": "SECRET-KEY",
                        "volumes": {"sd": {"mounted": True, "free": 1024 * 1024}},
                    })
                elif self.path.startswith("/api/apps"):
                    self._send(200, {"installed": True, "id": "demo", "version": 1, "volume": "sd"})
                elif self.path.startswith("/api/package?upload="):
                    state["poll_count"] += 1
                    if state["poll_mode"] == "done":
                        self._send(200, {
                            "state": "done", "phase": "cleanup",
                            "completed_bytes": 100, "total_bytes": 100,
                            "code_committed": True, "token": "DROP-ME",
                        })
                    else:
                        self._send(200, {
                            "state": "failed", "phase": "verifying",
                            "reason_code": "missing_import",
                            "missing_symbol": "unresolved_fn",
                            "message": "missing firmware symbol",
                        })
                else:
                    self._send(404, {"error": "not_found"})

            def do_PUT(self):
                length = int(self.headers.get("Content-Length", "0"))
                self.rfile.read(length)
                state["seen_origin"] = self.headers.get("Origin")
                state["seen_csrf"] = self.headers.get("X-CSRF-Token")
                state["seen_cookie"] = self.headers.get("Cookie")
                self._send(202, {"state": "running", "phase": "checking"})

        server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with tempfile.TemporaryDirectory(prefix="epd-dev-push-") as tmp:
                sap = self._make_sap(tmp, version=2)
                manifest, size = epd_dev.inspect_sap_manifest(sap)
                self.assertEqual(manifest["id"], "demo")
                self.assertGreater(size, 80)

                # Push succeeds and enforces Cookie + CSRF + Origin
                buf = io.StringIO()
                with redirect_stdout(buf):
                    epd_dev.cmd_push(argparse.Namespace(
                        sap=str(sap), host="127.0.0.1", port=port, volume="sd",
                        user="admin", password="pw", timeout=10,
                    ))
                self.assertEqual(state["seen_csrf"], "csrf-xyz")
                self.assertEqual(state["seen_cookie"], "epd_session=sess123")
                self.assertEqual(state["seen_origin"], f"http://127.0.0.1:{port}")

                # Structured failure reports reason_code + missing_symbol
                state["poll_mode"] = "failed"
                with redirect_stdout(io.StringIO()):
                    with self.assertRaises(SystemExit) as cm:
                        epd_dev.cmd_push(argparse.Namespace(
                            sap=str(sap), host="127.0.0.1", port=port, volume="sd",
                            user="admin", password="pw", timeout=10,
                        ))
                self.assertIn("missing_import", str(cm.exception))
                self.assertIn("unresolved_fn", str(cm.exception))

                # Sanitized diag exports zero credentials
                diag_out = Path(tmp) / "diag.json"
                with redirect_stdout(io.StringIO()):
                    epd_dev.cmd_diag(argparse.Namespace(
                        host="127.0.0.1", http_port=port, user="admin", password="pw",
                        upload="abc123", port=None, baud=1000000, reboot=False, output=str(diag_out),
                    ))
                text = diag_out.read_text(encoding="utf-8")
                self.assertNotIn("MUST-NOT-APPEAR", text)
                self.assertNotIn("SECRET-KEY", text)
                self.assertNotIn("DROP-ME", text)
                parsed = json.loads(text)
                self.assertTrue(parsed["sanitized"])
                self.assertEqual(parsed["portal"]["info"]["target"], "sf32lb57-epd-gyd7n6_hcpu")
        finally:
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    suite = unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    raise SystemExit(0 if result.wasSuccessful() else 1)
