"""Read-only, zero-toolchain validator for distributable .sap packages (local & community CI)."""

import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from check_app_imports import ENTRY_SYMBOLS, PRIVATE_MEMORY_IMPORTS, load_exports
from package_app import (SAP_HEADER, SAP_MAGIC, SAP_MAX_BYTES, SAP_MAX_FILES,
                         SAP_MAX_MANIFEST, SAP_RECORD, SAP_VERSION, elf_load_bytes,
                         relative_name)

RESERVED_IDS = frozenset({'all', 'none', 'Main', 'settings', 'files', 'portal'})
SHT_REL = 9
SHT_DYNSYM = 11
STB_LOCAL = 0
STB_GLOBAL = 1
STT_OBJECT = 1
STT_FUNC = 2


def _cstr(blob, offset):
    if offset >= len(blob):
        raise ValueError('ELF string offset out of bounds')
    end = blob.find(b'\0', offset)
    if end < 0:
        raise ValueError('Unterminated ELF string')
    return blob[offset:end].decode('utf-8', errors='replace')


def inspect_elf32_symbols(data):
    """Pure-Python ARM ELF32 import/export inspector matching RT-Thread dlelf.c semantics.

    In RT-Thread dlelf.c, EVERY relocation in SHT_REL referencing a symbol with
    st_shndx == 0 and binding != STB_LOCAL (including STB_WEAK) must resolve in
    the kernel RTM symbol table.
    """
    load_bytes = elf_load_bytes(data)
    shoff, _, _, _, _, shentsize, shnum, shstrndx = struct.unpack_from('<IIHHHHHH', data, 32)
    if shentsize != 40 or shoff + shnum * shentsize > len(data):
        raise ValueError('Invalid ELF section headers')
    sections = [struct.unpack_from('<10I', data, shoff + i * shentsize) for i in range(shnum)]
    imports = set()
    defined = set()

    for sh_name, sh_type, _, _, sh_offset, sh_size, sh_link, _, _, sh_entsize in sections:
        if sh_type == SHT_REL:
            if sh_link >= shnum:
                raise ValueError('Invalid SHT_REL sh_link')
            sym_sec = sections[sh_link]
            sym_off, sym_size, sym_str_idx = sym_sec[4], sym_sec[5], sym_sec[6]
            if sym_str_idx >= shnum:
                raise ValueError('Invalid symtab sh_link')
            str_sec = sections[sym_str_idx]
            strtab = data[str_sec[4]:str_sec[4] + str_sec[5]]
            rel_count = sh_size // 8
            for i in range(rel_count):
                _, r_info = struct.unpack_from('<2I', data, sh_offset + i * 8)
                sym_idx = r_info >> 8
                if sym_idx * 16 + 16 > sym_size:
                    raise ValueError('Relocation symbol index out of bounds')
                st_name, _, _, st_info, _, st_shndx = struct.unpack_from('<IIIBBH', data, sym_off + sym_idx * 16)
                bind = st_info >> 4
                if st_shndx == 0 and bind != STB_LOCAL:
                    imports.add(_cstr(strtab, st_name))
        elif sh_type == SHT_DYNSYM:
            if sh_link >= shnum:
                raise ValueError('Invalid SHT_DYNSYM sh_link')
            str_sec = sections[sh_link]
            strtab = data[str_sec[4]:str_sec[4] + str_sec[5]]
            for i in range(sh_size // 16):
                st_name, _, _, st_info, _, st_shndx = struct.unpack_from('<IIIBBH', data, sh_offset + i * 16)
                bind, stype = st_info >> 4, st_info & 0xf
                if st_shndx != 0 and bind == STB_GLOBAL and stype in (STT_FUNC, STT_OBJECT):
                    defined.add(_cstr(strtab, st_name))
    return load_bytes, sorted(imports), sorted(defined)


def verify_sap(sap_path, exports_path=None, expected_target=None):
    sap_path = Path(sap_path).resolve()
    raw = sap_path.read_bytes()
    size = len(raw)
    if size < SAP_HEADER.size or size > SAP_MAX_BYTES:
        raise ValueError('Invalid SAP archive size')
    magic, version, file_count, total_size, reserved = SAP_HEADER.unpack_from(raw, 0)
    if (magic, version, total_size, reserved) != (SAP_MAGIC, SAP_VERSION, size, 0):
        raise ValueError('Invalid SAP header')
    if not 2 <= file_count <= SAP_MAX_FILES:
        raise ValueError('Invalid SAP file count')

    offset = SAP_HEADER.size
    files = {}
    previous = b''
    for idx in range(file_count):
        if offset + SAP_RECORD.size > size:
            raise ValueError('Truncated SAP record')
        path_len, r1, payload_size, checksum, r2 = SAP_RECORD.unpack_from(raw, offset)
        offset += SAP_RECORD.size
        if r1 or r2 or offset + path_len + payload_size > size:
            raise ValueError('Corrupt SAP record framing')
        name_bytes = raw[offset:offset + path_len]
        offset += path_len
        name = relative_name(name_bytes.decode('utf-8'))
        payload = raw[offset:offset + payload_size]
        offset += payload_size
        if hashlib.sha256(payload).digest() != checksum:
            raise ValueError(f'SHA-256 mismatch for {name}')
        if idx == 0 and name != 'app.json':
            raise ValueError('Record 0 must be app.json')
        elif idx == 1 and name != 'files.sha256':
            raise ValueError('Record 1 must be files.sha256')
        elif idx >= 2:
            if name in ('app.json', 'files.sha256') or name_bytes <= previous:
                raise ValueError(f'Non-canonical SAP file order at {name}')
            previous = name_bytes
        files[name] = payload
    if offset != size:
        raise ValueError('Trailing bytes in SAP archive')

    if len(files['app.json']) > SAP_MAX_MANIFEST:
        raise ValueError('app.json exceeds 64 KiB')
    manifest = json.loads(files['app.json'].decode('utf-8'))
    app_id = manifest.get('id', '')
    if not isinstance(app_id, str) or not re.fullmatch(r'[a-z0-9_]{1,7}', app_id) or app_id in RESERVED_IDS:
        raise ValueError(f'Invalid or reserved app ID: {app_id!r}')
    if manifest.get('package_format') != 1 or manifest.get('abi') != 2:
        raise ValueError('Expected package_format=1 and abi=2')
    if expected_target and manifest.get('target') and manifest['target'] != expected_target:
        raise ValueError(f'Target mismatch: package={manifest["target"]}, expected={expected_target}')

    index_bytes = files['files.sha256']
    if hashlib.sha256(index_bytes).hexdigest() != manifest.get('files_sha256'):
        raise ValueError('files.sha256 digest mismatch')
    indexed = {}
    for line in index_bytes.decode('utf-8').splitlines():
        digest, sep, name = line.partition('  ')
        if not sep or not re.fullmatch(r'[0-9a-f]{64}', digest):
            raise ValueError(f'Invalid files.sha256 line: {line!r}')
        indexed[name] = digest
    if set(indexed) != set(files) - {'app.json', 'files.sha256'}:
        raise ValueError('files.sha256 does not match archive payloads')
    for name, digest in indexed.items():
        if hashlib.sha256(files[name]).hexdigest() != digest:
            raise ValueError(f'Payload digest mismatch vs files.sha256: {name}')

    exports = set(load_exports(exports_path)) if exports_path else None
    modules_report = {}
    resources_only = manifest.get('kind') == 'resources'
    if not resources_only:
        main_so = f'{app_id}.so'
        if main_so not in files:
            raise ValueError(f'Missing main module {main_so}')
        to_check = [(main_so, manifest.get('load_bytes'), True)]
        for lib, span in (manifest.get('libraries') or {}).items():
            to_check.append((f'codecs/{lib}.so', span, False))
        for mod_name, expected_span, is_main in to_check:
            if mod_name not in files:
                raise ValueError(f'Missing declared module {mod_name}')
            span, imports, defined = inspect_elf32_symbols(files[mod_name])
            if expected_span and span != expected_span:
                raise ValueError(f'{mod_name}: load_bytes mismatch ({span} != {expected_span})')
            private = sorted(set(imports) & PRIVATE_MEMORY_IMPORTS)
            if private:
                raise ValueError(f'{mod_name}: forbidden private imports: {", ".join(private)}')
            if is_main:
                required_entries = set(ENTRY_SYMBOLS)
                if manifest.get('background'):
                    required_entries.add('epd_app_background')
                missing_entries = sorted(required_entries - set(defined))
                if missing_entries:
                    raise ValueError(f'{mod_name}: missing entry symbols: {", ".join(missing_entries)}')
            if exports is not None:
                missing = sorted(set(imports) - exports)
                if missing:
                    raise ValueError(f'{mod_name}: unresolved firmware imports: {", ".join(missing)}')
            modules_report[mod_name] = {'load_bytes': span, 'import_count': len(imports)}

    return {
        'status': 'ok',
        'id': app_id,
        'name': manifest.get('name'),
        'version': manifest.get('version'),
        'data_version': manifest.get('data_version'),
        'target': manifest.get('target', ''),
        'build_id': manifest.get('build_id', ''),
        'archive_bytes': size,
        'archive_sha256': hashlib.sha256(raw).hexdigest(),
        'installed_bytes': sum(len(v) for v in files.values()),
        'files': len(files),
        'modules': modules_report,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sap', type=Path, help='Path to .sap archive')
    parser.add_argument('--exports', type=Path, help='Optional firmware exports.json or main.elf')
    parser.add_argument('--target', help='Optional expected board target')
    args = parser.parse_args()
    try:
        report = verify_sap(args.sap, exports_path=args.exports, expected_target=args.target)
        print(json.dumps(report, ensure_ascii=False, indent=2))
    except (OSError, ValueError) as error:
        print(json.dumps({'status': 'error', 'error': str(error)}, ensure_ascii=False, indent=2))
        raise SystemExit(1)


if __name__ == '__main__':
    main()
