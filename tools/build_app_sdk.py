"""Package a self-contained, portable epd-app-sdk bundle for external app developers."""

import argparse
import hashlib
import json
import re
import shutil
import tempfile
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

from check_app_imports import PRIVATE_MEMORY_IMPORTS, write_exports_json

ROOT = Path(__file__).resolve().parents[1]
SCHEMA_PATH = ROOT / 'tools/app.schema.json'

# Headers mirrored into <sdk>/include/ preserving relative paths.
INCLUDE_TREES = (
    ('src/platform', '*.h'),
    ('src/ui/platform', '*.h'),
    ('src/services', '*.h'),
    ('src/services/net', '*.h'),
    ('components/compute/include', '*.h'),
)
# Internal implementation headers that must NOT be exposed in external SDKs or public API index.
EXCLUDED_HEADER_NAMES = frozenset({
    'epd_audio_alloc.h',
    'epd_wlan_alloc.h',
    'app_installer_io.h',
    'app_package_io.h',
    'epd_svg.h',
})
EXTRA_HEADERS = (
    'src/ui/ui_settings.h',
    'src/ui/apps/app_files.h',
    'src/ui/apps/ui_ai_settings.h',
    'src/ui/apps/ui_speech_settings.h',
)
TOOL_FILES = (
    'native_module.py',
    'i18n.py',
    'package_app.py',
    'check_app_imports.py',
    'runtime_paths.py',
    'epd_dev.py',
    'check_community_sap.py',
    'app.schema.json',
)
FIRMWARE_FILES = (
    'rtconfig.h',
    'cconfig.h',
    'ptab.h',
    'custom_mem_map.h',
    'rtua.py',
    'app-profile.json',
    'epd_app_profile.h',
)

PORTABLE_SCONSTRUCT = """from pathlib import Path
import json
import os
import sys
from SCons.Script import ARGUMENTS
from ua import BuildLibrary
import rtconfig

cwd = Path(Dir('#').abspath)
sdk_arg = ARGUMENTS.get('EPD_SDK') or os.environ.get('EPD_SDK')
if sdk_arg:
    bundle = Path(sdk_arg).resolve()
elif 'PLATFORM_ROOT' in ARGUMENTS:
    bundle = Path(ARGUMENTS['PLATFORM_ROOT']).resolve()
else:
    bundle = next(
        (parent for parent in cwd.parents
         if (parent / 'tools/native_module.py').is_file()),
        None,
    )
    if bundle is None:
        raise RuntimeError('Pass EPD_SDK=<epd-app-sdk dir> or PLATFORM_ROOT=<repo dir>')

fw_arg = ARGUMENTS.get('FIRMWARE')
if fw_arg:
    firmware = Path(fw_arg)
    if not firmware.is_absolute():
        firmware = (bundle / 'project' / firmware) if (bundle / 'project').is_dir() else (bundle / firmware)
else:
    firmware = (bundle / 'firmware') if (bundle / 'firmware').is_dir() else (
        bundle / 'project/build_sf32lb57-epd-gyd7n6_hcpu')
firmware = firmware.resolve()

sys.path.insert(0, str(bundle / 'tools'))
from native_module import configure
configure(bundle, firmware, cwd)
app_id = json.loads((cwd / 'app.json').read_text(encoding='utf-8'))['id']
sifli_sdk = os.environ.get('SIFLI_SDK')
rtt_root = (Path(sifli_sdk).resolve() / 'rtos/rtthread') if sifli_sdk else (bundle / 'SiFli-SDK/rtos/rtthread')
BuildLibrary(app_id + '.so', 'SConscript', 'app', BSP_ROOT=str(firmware), RTT_ROOT=str(rtt_root))
"""


def is_excluded_header(name):
    return name in EXCLUDED_HEADER_NAMES or name.endswith('_internal.h')


def load_app_schema():
    return json.loads(SCHEMA_PATH.read_text(encoding='utf-8'))


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def strip_c_non_declarations(text):
    """Strip comments, extern C guards, #define macro lines, and brace-enclosed function bodies."""
    text = re.sub(r'/\*[\s\S]*?\*/', ' ', text)
    text = re.sub(r'//[^\n]*', ' ', text)
    text = re.sub(r'^[ \t]*#[ \t]*ifdef\s+__cplusplus[\s\S]*?^[ \t]*#[ \t]*endif\b[^\n]*', '', text, flags=re.MULTILINE)
    # Remove #define directives (including backslash-continued lines)
    text = re.sub(r'^[ \t]*#[ \t]*define\b(?:[^\n\\]|\\(?:\r?\n|.))*', '', text, flags=re.MULTILINE)
    # Remove brace-enclosed bodies (inline functions / struct / enum blocks) iteratively
    out = []
    depth = 0
    for ch in text:
        if ch == '{':
            depth += 1
            out.append(' ')
        elif ch == '}':
            if depth > 0:
                depth -= 1
            out.append(' ')
        elif depth == 0:
            out.append(ch)
    return ''.join(out)


def extract_api_index(include_root, exported_symbols):
    """Map firmware-exported public symbols to declaring public headers (zero drift)."""
    exported = set(exported_symbols) - set(PRIVATE_MEMORY_IMPORTS)
    fn_re = re.compile(r'\b([A-Za-z_][A-Za-z0-9_]*)\s*\(')
    extern_obj_re = re.compile(r'\bextern\b[^;]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*;')
    headers = {}
    found = set()
    for path in sorted(include_root.rglob('*.h')):
        if is_excluded_header(path.name):
            continue
        rel = path.relative_to(include_root).as_posix()
        cleaned = strip_c_non_declarations(path.read_text(encoding='utf-8', errors='replace'))
        syms = {m.group(1) for m in fn_re.finditer(cleaned) if m.group(1) in exported}
        syms.update(m.group(1) for m in extern_obj_re.finditer(cleaned) if m.group(1) in exported)
        if syms:
            sorted_syms = sorted(syms)
            headers[rel] = sorted_syms
            found.update(sorted_syms)
    return {
        'schema_version': 1,
        'exported_total': len(exported_symbols),
        'indexed_in_platform_headers': len(found),
        'headers': headers,
    }


def agents_markdown(profile, export_count):
    board = profile.get('board', 'sf32lb57-epd-gyd7n6_hcpu')
    build_id = profile.get('build_id', '')
    sdk_commit = profile.get('sdk_commit', '')
    return f"""# SiFli-EPD-Platform App SDK (`{board}`)

- **Target**: `{board}` (ABI `2`, Package Format `1`)
- **Firmware Build ID**: `{build_id}`
- **Locked SiFli-SDK Commit**: `{sdk_commit}`
- **Exported Firmware Symbols**: {export_count} (see `firmware/exports.json` and `docs/api-index.json`)

## 5-Minute Workflow (Human & AI Coding Assistants)

1. Activate the matching Windows native SiFli SDK (`SiFli-SDK/export.ps1`) so `SIFLI_SDK`, `scons`, and `arm-none-eabi-gcc` are in PATH.
2. Create an app from a template anywhere on disk (spaces in path are supported):
   ```powershell
   python tools/epd_dev.py init myapp --template hello --dir "C:/work/my app"
   ```
3. Build, check imports against `firmware/exports.json`, and package `.sap`:
   ```powershell
   python tools/epd_dev.py build --dir "C:/work/my app"
   ```
4. Push directly to a device on LAN/AP (reuses existing Portal login):
   ```powershell
   python tools/epd_dev.py push "C:/work/my app/output/myapp.sap" --host 192.168.169.1 --volume sd --user admin
   ```

## Hard Platform Rules

- App `id` must match `[a-z0-9_]{{1,7}}`, matching `EPD_APP_DEFINE("<id>")` and `<id>.so`.
- Export `app_main` and `epd_app_info` via `exports.map` (plus `epd_app_background` when `"background": true`, and `module_init`/`module_cleanup` when using `i18n/`).
- Allocate large buffers via `epd_app_alloc(..., EPD_APP_PSRAM)` and free on `GUI_APP_MSG_ONSTOP`.
- Never import platform-private memory settlement symbols (`firmware/exports.json` -> `private_blocked`).
- External `.sap` packages contain HCPU `.so` code only; use built-in ACPU compute services via `platform/epd_compute.h` rather than shipping ACPU binaries.
- Internal Flash LittleFS is 4.625 MiB total; keep Flash apps compact or install large apps on TF (`--volume sd`).
"""


def copy_template(src_dir, dst_dir):
    ignore = shutil.ignore_patterns('output', '__pycache__', '.sconsign*', 'build.py', 'README.md')
    shutil.copytree(src_dir, dst_dir, ignore=ignore)
    (dst_dir / 'SConstruct').write_text(PORTABLE_SCONSTRUCT, encoding='utf-8')


def build_sdk(firmware_dir, output_zip=None, output_dir=None, nm=None):
    firmware_dir = Path(firmware_dir).resolve()
    profile_path = firmware_dir / 'app-profile.json'
    main_elf = firmware_dir / 'main.elf'
    for req in (profile_path, main_elf, firmware_dir / 'rtconfig.h', firmware_dir / 'rtua.py'):
        if not req.is_file():
            raise FileNotFoundError(f'Missing firmware build artifact: {req}')
    profile = json.loads(profile_path.read_text(encoding='utf-8'))
    nm_path = nm or shutil.which('arm-none-eabi-nm')
    if not nm_path:
        raise RuntimeError('arm-none-eabi-nm not found in PATH; activate SiFli-SDK/export.ps1 first')

    with tempfile.TemporaryDirectory(prefix='epd-app-sdk-') as tmp:
        stage = Path(output_dir).resolve() if output_dir else Path(tmp) / 'epd-app-sdk'
        if stage.exists():
            shutil.rmtree(stage)
        stage.mkdir(parents=True, exist_ok=True)

        # 1. Firmware configuration & lightweight exports.json
        fw_out = stage / 'firmware'
        fw_out.mkdir()
        for name in FIRMWARE_FILES:
            src = firmware_dir / name
            if src.is_file():
                shutil.copyfile(src, fw_out / name)
        exports_payload = write_exports_json(main_elf, nm_path, fw_out / 'exports.json', profile=profile)

        # 2. Mirrored public headers (excluding internal implementation headers)
        inc_out = stage / 'include'
        for rel_dir, pattern in INCLUDE_TREES:
            src_dir = ROOT / rel_dir
            if not src_dir.is_dir():
                continue
            for header in sorted(src_dir.glob(pattern)):
                if is_excluded_header(header.name):
                    continue
                dst = inc_out / rel_dir / header.name
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(header, dst)
        for rel_file in EXTRA_HEADERS:
            src = ROOT / rel_file
            if src.is_file():
                dst = inc_out / rel_file
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(src, dst)

        # 3. Portable tools
        tools_out = stage / 'tools'
        tools_out.mkdir()
        for name in TOOL_FILES:
            src = ROOT / 'tools' / name
            if src.is_file():
                shutil.copyfile(src, tools_out / name)

        # 4. Templates
        tpl_out = stage / 'templates'
        tpl_out.mkdir()
        for tpl_name, src_rel in (('hello', 'modules/hello'),
                                  ('cfgdemo', 'modules/cfgdemo'),
                                  ('managed', 'docs/examples/managed_app'),
                                  ('ai', 'docs/examples/ai_summary')):
            src = ROOT / src_rel
            if src.is_dir():
                copy_template(src, tpl_out / tpl_name)

        # 5. Docs, API index & single-source schema
        docs_out = stage / 'docs'
        docs_out.mkdir()
        api_index = extract_api_index(inc_out, exports_payload['exports'])
        (docs_out / 'api-index.json').write_text(
            json.dumps(api_index, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        (docs_out / 'app.schema.json').write_text(
            json.dumps(load_app_schema(), ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        (docs_out / 'AGENTS.md').write_text(
            agents_markdown(profile, exports_payload['export_count']), encoding='utf-8')

        # 6. SDK manifest
        manifest = {
            'sdk_bundle_format': 1,
            'target': profile.get('board', ''),
            'build_id': profile.get('build_id', ''),
            'platform_commit': profile.get('platform_commit', ''),
            'sdk_commit': profile.get('sdk_commit', ''),
            'compiler': profile.get('compiler', ''),
            'export_count': exports_payload['export_count'],
            'exports_sha256': sha256_bytes((fw_out / 'exports.json').read_bytes()),
            'profile_sha256': sha256_bytes((fw_out / 'app-profile.json').read_bytes()),
        }
        (stage / 'sdk-manifest.json').write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')

        result = {'manifest': manifest, 'directory': str(stage) if output_dir else None}
        if output_zip:
            output_zip = Path(output_zip).resolve()
            output_zip.parent.mkdir(parents=True, exist_ok=True)
            tmp_zip = output_zip.with_suffix('.zip.tmp')
            with ZipFile(tmp_zip, 'w', compression=ZIP_DEFLATED, compresslevel=6) as zf:
                for path in sorted(stage.rglob('*')):
                    if path.is_file():
                        zf.write(path, arcname=path.relative_to(stage).as_posix())
            tmp_zip.replace(output_zip)
            result['zip'] = str(output_zip)
            result['zip_bytes'] = output_zip.stat().st_size
            result['zip_sha256'] = sha256_bytes(output_zip.read_bytes())
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--firmware', type=Path, default=ROOT / 'project/build_sf32lb57-epd-gyd7n6_hcpu')
    parser.add_argument('--output-zip', type=Path, help='Output .zip archive path')
    parser.add_argument('--output-dir', type=Path, help='Optional unpacked SDK directory')
    parser.add_argument('--nm', help='Path to arm-none-eabi-nm')
    args = parser.parse_args()
    args.firmware = args.firmware.resolve()
    if not args.output_zip and not args.output_dir:
        args.output_zip = args.firmware / f'epd-app-sdk-{args.firmware.name.removeprefix("build_")}.zip'
    info = build_sdk(args.firmware, output_zip=args.output_zip, output_dir=args.output_dir, nm=args.nm)
    print(json.dumps(info, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
