"""Thin developer CLI for SiFli-EPD-Platform dynamic apps: init, check, build, push, device-info, logs."""

import argparse
import getpass
import http.client
import json
import os
import re
import secrets
import shutil
import struct
import subprocess
import sys
import time
import urllib.parse
from pathlib import Path

HERE = Path(__file__).resolve().parent
BUNDLE_ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from check_app_imports import verify as verify_imports
from i18n import merge_tables, read_json, validate_metadata
from package_app import build_sap


def resolve_sdk_and_firmware(sdk_arg=None, firmware_arg=None):
    sdk = Path(sdk_arg).resolve() if sdk_arg else BUNDLE_ROOT
    if firmware_arg:
        firmware = Path(firmware_arg).resolve()
    elif (sdk / 'firmware/app-profile.json').is_file():
        firmware = (sdk / 'firmware').resolve()
    elif (sdk / 'project/build_sf32lb57-epd-gyd7n6_hcpu/app-profile.json').is_file():
        firmware = (sdk / 'project/build_sf32lb57-epd-gyd7n6_hcpu').resolve()
    else:
        raise FileNotFoundError(
            'Cannot locate firmware artifacts (app-profile.json). Pass --sdk or --firmware.')
    return sdk, firmware


def resolve_exports_source(firmware):
    exports_json = firmware / 'exports.json'
    if exports_json.is_file():
        return exports_json
    main_elf = firmware / 'main.elf'
    if main_elf.is_file():
        return main_elf
    raise FileNotFoundError(f'Neither exports.json nor main.elf found in {firmware}')


def cmd_init(args):
    app_id = args.id
    if not re.fullmatch(r'[a-z0-9_]{1,7}', app_id) or app_id in ('all', 'none'):
        raise ValueError(f'Invalid app ID {app_id!r}: expected 1-7 lowercase letters, digits or underscores')
    sdk = Path(args.sdk).resolve() if args.sdk else BUNDLE_ROOT
    template_map = {
        'managed': 'managed_app',
        'ai': 'ai_summary',
    }
    template_candidates = [
        sdk / 'templates' / args.template,
        sdk / 'modules' / args.template,
        sdk / 'docs/examples' / template_map.get(args.template, args.template),
    ]
    template_dir = next((p for p in template_candidates if p.is_dir()), None)
    if template_dir is None:
        raise FileNotFoundError(f'Template {args.template!r} not found under {sdk}')
    target = Path(args.dir).resolve()
    if target.exists():
        raise FileExistsError(f'Target directory already exists: {target}')
    shutil.copytree(template_dir, target,
                    ignore=shutil.ignore_patterns('output', '__pycache__', '.sconsign*', 'build.py', 'README.md'))

    manifest_path = target / 'app.json'
    manifest = read_json(manifest_path)
    old_id = manifest['id']
    manifest['id'] = app_id
    if args.name:
        manifest['name'] = args.name
        if isinstance(manifest.get('localized_names'), dict):
            for k in manifest['localized_names']:
                manifest['localized_names'][k] = args.name
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')

    # Update single-source ID macros / literals in template C sources.
    for path in sorted(target.rglob('*')):
        if path.suffix in ('.c', '.h') and path.is_file():
            text = path.read_text(encoding='utf-8')
            updated = text.replace(f'EPD_APP_DEFINE("{old_id}")', f'EPD_APP_DEFINE("{app_id}")')
            updated = updated.replace(f'"{old_id}"', f'"{app_id}"') if path.name == 'app_id.h' else updated
            updated = re.sub(
                r'(gui_app_regist_msg_handler_ext\s*\(\s*)"' + re.escape(old_id) + r'"',
                r'\1"' + app_id + '"',
                updated,
            )
            updated = re.sub(
                r'(gui_app_create_page_for_app_ext\s*\(\s*)"' + re.escape(old_id) + r'"',
                r'\1"' + app_id + '"',
                updated,
            )
            updated = re.sub(
                r'(storage_app_path\s*\([^,]+,[^,]+,\s*)"' + re.escape(old_id) + r'"',
                r'\1"' + app_id + '"',
                updated,
            )
            if updated != text:
                path.write_text(updated, encoding='utf-8')

    # Always write a portable SConstruct supporting EPD_SDK and PLATFORM_ROOT.
    sconstruct = target / 'SConstruct'
    if (sdk / 'templates/hello/SConstruct').is_file():
        shutil.copyfile(sdk / 'templates/hello/SConstruct', sconstruct)
    elif (sdk / 'docs/examples/ai_summary/SConstruct').is_file():
        shutil.copyfile(sdk / 'docs/examples/ai_summary/SConstruct', sconstruct)
    else:
        try:
            from build_app_sdk import PORTABLE_SCONSTRUCT
            sconstruct.write_text(PORTABLE_SCONSTRUCT, encoding='utf-8')
        except ImportError:
            pass

    print(json.dumps({'status': 'ok', 'id': app_id, 'template': args.template, 'dir': str(target)},
                     ensure_ascii=False, indent=2))


def validate_project_static(app_dir):
    app_dir = Path(app_dir).resolve()
    manifest_path = app_dir / 'app.json'
    if not manifest_path.is_file():
        raise FileNotFoundError(f'Missing app.json in {app_dir}')
    manifest = read_json(manifest_path)
    app_id = manifest.get('id', '')
    if not re.fullmatch(r'[a-z0-9_]{1,7}', str(app_id)):
        raise ValueError(f'Invalid app.json id: {app_id!r}')
    tables = sorted((app_dir / 'i18n').rglob('*.json')) if (app_dir / 'i18n').is_dir() else []
    default_locale = validate_metadata(manifest, required=bool(tables))
    if tables:
        table = merge_tables(tables, default_locale)
        validate_metadata(manifest, table['locales'], required=True)
    if not (app_dir / 'exports.map').is_file():
        raise FileNotFoundError(f'Missing exports.map in {app_dir}')
    return manifest


def convert_icon(icon_png, out_dir, sifli_sdk):
    ezip = Path(sifli_sdk) / 'tools/png2ezip/ezip.exe'
    if not ezip.is_file():
        raise FileNotFoundError(f'ezip.exe not found at {ezip}')
    out_dir.mkdir(parents=True, exist_ok=True)
    res = subprocess.run([
        str(ezip), '-convert', str(icon_png), '-rgb565', '-lvgl_version', '9',
        '-binfile', '2', '-binext', '.ezip', '-dpt', '1', '-chip', 'sf57x',
        '-outdir', str(out_dir),
    ], capture_output=True, text=True)
    generated = out_dir / (icon_png.stem + '.ezip')
    if res.returncode != 0 or not generated.is_file():
        raise RuntimeError(f'Icon conversion failed:\n{res.stdout}\n{res.stderr}')
    data = generated.read_bytes()
    png = icon_png.read_bytes()
    width, height = struct.unpack_from('>II', png, 16)
    magic, _, flags, w, h, _, _ = struct.unpack_from('<BB5H', data)
    if len(data) <= 12 or magic != 0x19 or not (flags & 0x100) or (w, h) != (width, height):
        raise ValueError(f'Invalid EZIP generated for {icon_png}')
    return generated


def write_compile_commands(app_dir, sdk, firmware):
    """Generate a lightweight compile_commands.json for IDE/clangd."""
    app_dir = Path(app_dir).resolve()
    profile = read_json(firmware / 'app-profile.json')
    cflags = profile.get('module_cflags', '')
    includes = [str(app_dir), str(app_dir / 'output/i18n'), str(firmware)]
    for sub in ('src', 'src/platform', 'src/services', 'src/services/net',
                'src/ui', 'src/ui/apps', 'src/ui/platform', 'components/compute/include'):
        for base in (sdk / 'include', sdk):
            d = base / sub
            if d.is_dir():
                includes.append(str(d))
                break
    inc_flags = ' '.join(f'-I"{p}"' for p in dict.fromkeys(includes))
    entries = []
    for src in sorted(app_dir.rglob('*.c')):
        if 'output' in src.relative_to(app_dir).parts:
            continue
        entries.append({
            'directory': str(app_dir),
            'command': f'arm-none-eabi-gcc {cflags} -DBUILD_DLMODULE -DHAVE_CCONFIG_H {inc_flags} -c "{src}"',
            'file': str(src),
        })
    out = app_dir / 'compile_commands.json'
    out.write_text(json.dumps(entries, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    return out


def cmd_check(args):
    app_dir = Path(args.dir).resolve()
    manifest = validate_project_static(app_dir)
    app_id = manifest['id']
    report = {'stage': 'check', 'status': 'ok', 'id': app_id, 'version': manifest['version'],
              'data_version': manifest['data_version']}
    so_path = app_dir / 'output' / f'{app_id}.so'
    if so_path.is_file():
        sdk, firmware = resolve_sdk_and_firmware(args.sdk, args.firmware)
        nm = shutil.which('arm-none-eabi-nm')
        if nm:
            verify_imports(so_path, resolve_exports_source(firmware), nm, application=True)
            report['imports'] = 'PASS'
    print(json.dumps(report, ensure_ascii=False, indent=2))


def cmd_build(args):
    app_dir = Path(args.dir).resolve()
    manifest = validate_project_static(app_dir)
    app_id = manifest['id']
    sdk, firmware = resolve_sdk_and_firmware(args.sdk, args.firmware)
    sifli_sdk = os.environ.get('SIFLI_SDK')
    nm = shutil.which('arm-none-eabi-nm')
    if not sifli_sdk or not nm:
        raise RuntimeError('Activate SiFli-SDK/export.ps1 first (SIFLI_SDK and arm-none-eabi-nm required)')

    scons_args = [
        sys.executable, '-m', 'SCons', '-C', str(app_dir),
        f'EPD_SDK={sdk}',
        f'PLATFORM_ROOT={sdk}',
        f'FIRMWARE={firmware}',
        f'-j{args.jobs}',
    ]
    res = subprocess.run(scons_args)
    if res.returncode != 0:
        raise SystemExit(res.returncode)

    so_path = app_dir / 'output' / f'{app_id}.so'
    if not so_path.is_file():
        raise FileNotFoundError(f'Expected built module at {so_path}')
    verify_imports(so_path, resolve_exports_source(firmware), nm, application=True)

    icon_ezip = None
    icon_png = app_dir / 'assets/icon.png'
    stage_res = app_dir / 'output/_staged_res'
    if stage_res.exists():
        shutil.rmtree(stage_res)
    has_res = False
    for folder in ('res', 'assets'):
        src_folder = app_dir / folder
        if not src_folder.is_dir():
            continue
        for item in sorted(src_folder.rglob('*')):
            if not item.is_file():
                continue
            rel = item.relative_to(src_folder).as_posix()
            if folder == 'assets' and rel == 'icon.png':
                continue
            dst = stage_res / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(item, dst)
            has_res = True
    if icon_png.is_file():
        icon_ezip = convert_icon(icon_png, app_dir / 'output/_images', sifli_sdk)

    out_sap = Path(args.output).resolve() if args.output else (app_dir / 'output' / f'{app_id}.sap')
    result = build_sap(app_dir / 'app.json', so_path, firmware / 'app-profile.json', out_sap,
                       resources=stage_res if has_res else None, icon=icon_ezip)
    result['imports'] = 'PASS'
    result['module'] = str(so_path)
    if args.compile_commands:
        result['compile_commands'] = str(write_compile_commands(app_dir, sdk, firmware))
    print(json.dumps(result, ensure_ascii=False, indent=2))


class PortalClient:
    """Reuse the device's existing Portal cookie + CSRF + same-origin HTTP protocol."""

    def __init__(self, host, port=80, timeout=20):
        self.host = host
        self.port = port
        self.timeout = timeout
        self.origin = f'http://{host}' if port == 80 else f'http://{host}:{port}'
        self.host_header = host if port == 80 else f'{host}:{port}'
        self.cookie = None
        self.csrf = None

    def _request(self, method, path, body=None, content_type=None):
        conn = http.client.HTTPConnection(self.host, self.port, timeout=self.timeout)
        headers = {'Host': self.host_header}
        if method != 'GET':
            headers['Origin'] = self.origin
        if self.cookie:
            headers['Cookie'] = self.cookie
        if self.csrf and method != 'GET':
            headers['X-CSRF-Token'] = self.csrf
        if content_type:
            headers['Content-Type'] = content_type
        if body is not None:
            headers['Content-Length'] = str(len(body))
        try:
            conn.request(method, path, body=body, headers=headers)
            resp = conn.getresponse()
            raw = resp.read()
            set_cookie = resp.getheader('Set-Cookie')
            if set_cookie and 'epd_session=' in set_cookie:
                self.cookie = set_cookie.split(';', 1)[0]
            return resp.status, raw
        finally:
            conn.close()

    def login(self, username, password):
        payload = json.dumps({'username': username, 'password': password}).encode('utf-8')
        status, raw = self._request('POST', '/api/session', body=payload, content_type='application/json')
        if status != 200:
            raise RuntimeError(f'Portal login failed ({status}): {raw.decode("utf-8", errors="replace")}')
        data = json.loads(raw.decode('utf-8'))
        self.csrf = data.get('csrf', '')
        return data

    def get_json(self, path):
        status, raw = self._request('GET', path)
        text = raw.decode('utf-8', errors='replace')
        try:
            data = json.loads(text) if text else {}
        except ValueError:
            data = {'raw': text}
        return status, data

    def upload_sap(self, sap_path, volume_index):
        upload_id = secrets.token_hex(16)
        payload = Path(sap_path).read_bytes()
        path = f'/api/package?upload={upload_id}&volume={volume_index}'
        status, raw = self._request('PUT', path, body=payload, content_type='application/octet-stream')
        text = raw.decode('utf-8', errors='replace')
        try:
            data = json.loads(text) if text else {}
        except ValueError:
            data = {'raw': text}
        return upload_id, status, data


def inspect_sap_manifest(sap_path):
    """Read embedded app.json from a .sap archive without external tools."""
    data = Path(sap_path).read_bytes()
    if len(data) < 32 or data[:8] != b'SIFLSAP\0':
        raise ValueError(f'Not a valid .sap archive: {sap_path}')
    path_len, _, size, _, _ = struct.unpack_from('<HHQ32sI', data, 32)
    name = data[80:80 + path_len].decode('utf-8')
    if name != 'app.json':
        raise ValueError('Invalid .sap framing: first record is not app.json')
    manifest_bytes = data[80 + path_len:80 + path_len + size]
    return json.loads(manifest_bytes.decode('utf-8')), len(data)


def cmd_device_info(args):
    password = args.password if args.password is not None else getpass.getpass('Portal password: ')
    client = PortalClient(args.host, args.port)
    client.login(args.user, password)
    st_info, info = client.get_json('/api/info')
    st_apps, apps = client.get_json('/api/apps')
    print(json.dumps({'info_status': st_info, 'info': info,
                      'apps_status': st_apps, 'apps': apps}, ensure_ascii=False, indent=2))


def cmd_push(args):
    sap_path = Path(args.sap).resolve()
    manifest, sap_bytes = inspect_sap_manifest(sap_path)
    app_id = manifest['id']
    volume_index = 0 if args.volume == 'flash' else 1
    password = args.password if args.password is not None else getpass.getpass('Portal password: ')

    client = PortalClient(args.host, args.port)
    client.login(args.user, password)

    # Read-only preflight snapshot if device supports extended /api/info and /api/apps.
    st_info, info = client.get_json('/api/info')
    if st_info == 200:
        dev_target = info.get('target')
        pkg_target = manifest.get('target')
        if dev_target and pkg_target and dev_target != pkg_target:
            raise SystemExit(f'Target mismatch: package is for {pkg_target}, device is {dev_target}')
        vols = info.get('volumes', {})
        vol_key = 'flash' if volume_index == 0 else 'sd'
        if vol_key in vols and vols[vol_key].get('mounted'):
            free_bytes = vols[vol_key].get('free', 0)
            est_needed = sap_bytes * 2 + 16384
            if free_bytes < est_needed:
                hint = ' (try --volume sd or uninstall first)' if volume_index == 0 else ''
                print(f'Warning: {vol_key} free={free_bytes} B may be tight for upload+staging (~{est_needed} B){hint}',
                      file=sys.stderr)

    st_apps, existing = client.get_json(f'/api/apps?id={urllib.parse.quote(app_id)}')
    if st_apps == 200 and existing.get('installed'):
        old_ver = existing.get('version', 0)
        old_vol = existing.get('volume')
        if old_vol is not None and old_vol != args.volume:
            raise SystemExit(
                f'App {app_id!r} is installed on {old_vol}; update on {old_vol} or uninstall before moving to {args.volume}.')
        if manifest['version'] <= old_ver:
            raise SystemExit(
                f'App {app_id!r} version {manifest["version"]} must be greater than installed version {old_ver}.')

    print(f'Uploading {sap_path.name} ({sap_bytes} B, id={app_id}, v{manifest["version"]}) -> {args.host} [{args.volume}]...')
    upload_id, status, result = client.upload_sap(sap_path, volume_index)
    if status not in (200, 202):
        print(json.dumps(result, ensure_ascii=False, indent=2))
        raise SystemExit(f'Upload rejected (HTTP {status})')

    deadline = time.monotonic() + args.timeout
    last_phase = None
    while time.monotonic() < deadline:
        st, poll = client.get_json(f'/api/package?upload={upload_id}')
        if st == 404:
            print('Upload record expired on device; re-checking /api/apps...')
            _, check = client.get_json(f'/api/apps?id={urllib.parse.quote(app_id)}')
            print(json.dumps(check, ensure_ascii=False, indent=2))
            raise SystemExit(0 if check.get('version') == manifest['version'] else 1)
        if st != 200:
            raise SystemExit(f'Polling failed (HTTP {st}): {poll}')
        phase = poll.get('phase')
        if phase != last_phase:
            print(f'  [{poll.get("state")}] phase={phase} ({poll.get("completed_bytes", 0)}/{poll.get("total_bytes", 0)})')
            last_phase = phase
        state = poll.get('state')
        if state in ('done', 'failed'):
            print(json.dumps(poll, ensure_ascii=False, indent=2))
            if state == 'done':
                return
            reason = poll.get('reason_code') or ''
            sym = poll.get('missing_symbol') or ''
            extra = f' ({reason}' + (f': {sym}' if sym else '') + ')' if reason else ''
            raise SystemExit(f'Install failed{extra}: {poll.get("message", "")}')
        time.sleep(0.5)
    raise SystemExit('Timed out waiting for install completion')


def cmd_logs(args):
    import serial
    end = time.monotonic() + args.timeout if args.timeout > 0 else None
    ser = serial.Serial(baudrate=args.baud, timeout=0.1)
    ser.port = args.port
    ser.dtr = False
    ser.rts = False
    ser.open()
    try:
        buf = bytearray()
        while end is None or time.monotonic() < end:
            chunk = ser.read(ser.in_waiting or 1)
            if not chunk:
                continue
            buf.extend(chunk)
            while b'\n' in buf:
                line, _, rest = buf.partition(b'\n')
                buf = bytearray(rest)
                text = line.decode('utf-8', errors='replace').rstrip('\r')
                if not args.filter or args.filter in text:
                    print(text, flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        ser.close()


SENSITIVE_KEY_PARTS = (
    'password', 'passwd', 'secret', 'token', 'csrf', 'cookie',
    'authorization', 'auth_header', 'api_key', 'apikey', 'psk', 'credential',
)


def sanitize_diag(value):
    """Recursively strip credentials, tokens, cookies, and private auth fields."""
    if isinstance(value, dict):
        cleaned = {}
        for k, v in value.items():
            low = str(k).lower()
            if any(part in low for part in SENSITIVE_KEY_PARTS):
                continue
            cleaned[k] = sanitize_diag(v)
        return cleaned
    if isinstance(value, list):
        return [sanitize_diag(item) for item in value]
    return value


def collect_serial_diag(port, baud=1000000, reboot=False):
    import serial
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 0.15
    ser.dtr = False
    ser.rts = False
    ser.open()
    try:
        def read_for(secs):
            end = time.monotonic() + secs
            buf = bytearray()
            while time.monotonic() < end:
                chunk = ser.read(4096)
                if chunk:
                    buf.extend(chunk)
            return buf.decode('utf-8', errors='replace')

        def run_cmd(command, wait=0.8):
            ser.reset_input_buffer()
            ser.write((command + '\r\n').encode('utf-8'))
            ser.flush()
            return read_for(wait).strip()

        out = {'port': port, 'baud': baud}
        if reboot:
            ser.reset_input_buffer()
            ser.write(b'\r\nreboot\r\n')
            ser.flush()
            boot = read_for(8.0)
            m = re.search(
                r'epd_boot:\s+target=(\S+)\s+variant=(\S+)\s+abi=(\S+)\s+build_id=(\S+)\s+boot_session=(\S+)',
                boot,
            )
            if m:
                out['boot'] = {
                    'target': m.group(1),
                    'variant': m.group(2),
                    'abi': int(m.group(3)) if m.group(3).isdigit() else m.group(3),
                    'build_id': m.group(4),
                    'boot_session': m.group(5),
                }
        out['ui_state'] = run_cmd('ui_state', 0.6)
        out['epd_stats'] = run_cmd('epd_stats', 0.6)
        out['free'] = run_cmd('free', 0.6)
        out['df'] = run_cmd('df', 0.6)
        if not any(out.get(k) for k in ('boot', 'ui_state', 'epd_stats', 'free')):
            out['note'] = 'No UART reply (device may be in sleep or release LIGHT mode; wake device or use --host)'
        return out
    finally:
        ser.close()


def cmd_diag(args):
    if not args.host and not args.port:
        raise ValueError('Pass at least one of --host (Portal) or --port (UART serial)')
    report = {
        'diag_format': 1,
        'sanitized': True,
        'collected_at_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
    }
    if args.host:
        password = args.password if args.password is not None else getpass.getpass('Portal password: ')
        client = PortalClient(args.host, args.http_port)
        client.login(args.user, password)
        st_info, info = client.get_json('/api/info')
        st_apps, apps = client.get_json('/api/apps')
        portal_block = {
            'info_status': st_info,
            'info': sanitize_diag(info),
            'apps_status': st_apps,
            'apps': sanitize_diag(apps),
        }
        if args.upload:
            st_pkg, pkg = client.get_json(f'/api/package?upload={urllib.parse.quote(args.upload)}')
            portal_block['package_status'] = st_pkg
            portal_block['package'] = sanitize_diag(pkg)
        report['portal'] = portal_block
    if args.port:
        report['serial'] = sanitize_diag(collect_serial_diag(args.port, args.baud, reboot=args.reboot))

    text = json.dumps(report, ensure_ascii=False, indent=2) + '\n'
    if args.output:
        out_path = Path(args.output).resolve()
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(text, encoding='utf-8')
        print(json.dumps({'status': 'ok', 'output': str(out_path), 'bytes': len(text.encode('utf-8'))},
                         ensure_ascii=False, indent=2))
    else:
        print(text, end='')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)

    p_init = sub.add_parser('init', help='Create a new app project from a template')
    p_init.add_argument('id', help='1-7 char lowercase app ID')
    p_init.add_argument('--dir', required=True, help='Destination project directory')
    p_init.add_argument('--template', default='hello', choices=('hello', 'cfgdemo', 'managed', 'ai'))
    p_init.add_argument('--name', help='Optional display name')
    p_init.add_argument('--sdk', help='Path to epd-app-sdk or platform repo')
    p_init.set_defaults(func=cmd_init)

    p_check = sub.add_parser('check', help='Validate app.json, i18n, and built .so imports')
    p_check.add_argument('--dir', default='.')
    p_check.add_argument('--sdk')
    p_check.add_argument('--firmware')
    p_check.set_defaults(func=cmd_check)

    p_build = sub.add_parser('build', help='Build .so, check imports, and package .sap')
    p_build.add_argument('--dir', default='.')
    p_build.add_argument('--sdk')
    p_build.add_argument('--firmware')
    p_build.add_argument('--output', help='Output .sap path')
    p_build.add_argument('--jobs', '-j', type=int, default=4)
    p_build.add_argument('--compile-commands', action='store_true')
    p_build.set_defaults(func=cmd_build)

    p_push = sub.add_parser('push', help='Upload and install a .sap via device Portal')
    p_push.add_argument('sap', help='Path to .sap package')
    p_push.add_argument('--host', required=True, help='Device IP address')
    p_push.add_argument('--port', type=int, default=80)
    p_push.add_argument('--volume', choices=('flash', 'sd'), default='sd')
    p_push.add_argument('--user', required=True)
    p_push.add_argument('--password')
    p_push.add_argument('--timeout', type=int, default=120)
    p_push.set_defaults(func=cmd_push)

    p_info = sub.add_parser('device-info', help='Query device snapshot and installed apps via Portal')
    p_info.add_argument('--host', required=True)
    p_info.add_argument('--port', type=int, default=80)
    p_info.add_argument('--user', required=True)
    p_info.add_argument('--password')
    p_info.set_defaults(func=cmd_device_info)

    p_logs = sub.add_parser('logs', help='Stream UART logs without toggling DTR/RTS')
    p_logs.add_argument('--port', required=True)
    p_logs.add_argument('--baud', type=int, default=1000000)
    p_logs.add_argument('--filter', default='')
    p_logs.add_argument('--timeout', type=float, default=0, help='0 = stream until Ctrl+C')
    p_logs.set_defaults(func=cmd_logs)

    p_diag = sub.add_parser('diag', help='Export sanitized device & installer diagnostics (zero credentials)')
    p_diag.add_argument('--host', help='Optional Portal IP address')
    p_diag.add_argument('--http-port', type=int, default=80)
    p_diag.add_argument('--user', default='admin')
    p_diag.add_argument('--password')
    p_diag.add_argument('--upload', help='Optional Portal upload ID to include job reason_code/phase')
    p_diag.add_argument('--port', help='Optional UART serial port (e.g. COM9)')
    p_diag.add_argument('--baud', type=int, default=1000000)
    p_diag.add_argument('--reboot', action='store_true', help='Reboot over UART to capture epd_boot banner')
    p_diag.add_argument('--output', help='Optional output JSON file path')
    p_diag.set_defaults(func=cmd_diag)

    args = parser.parse_args()
    try:
        args.func(args)
    except (OSError, ValueError, RuntimeError) as error:
        print(f'ERROR: {error}', file=sys.stderr)
        raise SystemExit(1)


if __name__ == '__main__':
    main()
