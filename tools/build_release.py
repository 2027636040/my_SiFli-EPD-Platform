"""One-command maintainer release bundler: verified firmware ZIP + portable epd-app-sdk ZIP."""

import argparse
import hashlib
import json
import sys
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from build_app_sdk import build_sdk

DEFAULT_BOARD = 'sf32lb57-epd-gyd7n6_hcpu'
IMAGES = {
    'ftab': 'ftab/ftab.bin',
    'bootloader': 'bootloader/bootloader.bin',
    'main:1': 'main.bin/ER_IROM1.bin',
    'main:2': 'main.bin/ER_IROM2.bin',
    'acpu': 'acpu/acpu.bin',
    'dfu': 'dfu/dfu.bin',
    'fs_root': 'fs_root.bin',
    'wave_table': 'waveform/epd_waveform.bin',
}
REQUIRED_IMAGES = frozenset({'ftab', 'bootloader', 'main:1', 'main:2', 'acpu', 'dfu', 'wave_table'})

BOARD_WAVEFORMS = {
    'sf32lb57-epd-gyd7n6_hcpu': ROOT / 'src/boards/epd_e0470a03_57x/waveform/epd_waveform.bin',
}


def resolve_image_path(firmware_dir, board, name, rel):
    candidate = Path(firmware_dir) / rel
    if candidate.is_file():
        return candidate
    if name == 'wave_table':
        fallback = BOARD_WAVEFORMS.get(board)
        if fallback and fallback.is_file():
            return fallback
    return None


def sha256_file(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for block in iter(lambda: f.read(65536), b''):
            h.update(block)
    return h.hexdigest()


def verify_partition_ranges(firmware_dir, board, ptab_path):
    ptab = json.loads(Path(ptab_path).read_text(encoding='utf-8'))
    flash, = [m for m in ptab if m.get('mem') == 'flash2']
    base = int(flash['base'], 0)
    ranges = {'ftab': (base, 0x10000), 'bootloader': (base + 0x10000, 0x10000)}
    for region in flash['regions']:
        name = region.get('name')
        if name in IMAGES:
            ranges[name] = (base + int(region['offset'], 0), int(region['max_size'], 0))
    images_meta = {}
    missing_required = []
    for name, rel in IMAGES.items():
        path = resolve_image_path(firmware_dir, board, name, rel)
        if path is None:
            if name in REQUIRED_IMAGES:
                missing_required.append(f'{name} ({rel})')
            continue
        size = path.stat().st_size
        addr, max_size = ranges[name]
        if size > max_size:
            raise ValueError(f'{name} ({size} B) exceeds partition max_size ({max_size} B)')
        images_meta[name] = {
            'path': rel,
            'source': str(path),
            'address': hex(addr),
            'bytes': size,
            'max_bytes': max_size,
            'sha256': sha256_file(path),
        }
    if missing_required:
        raise FileNotFoundError('Missing required firmware images: ' + ', '.join(missing_required))
    return images_meta


def bundle_release(firmware_dir, output_dir, nm=None):
    firmware_dir = Path(firmware_dir).resolve()
    output_dir = Path(output_dir).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)
    profile = json.loads((firmware_dir / 'app-profile.json').read_text(encoding='utf-8'))
    board = profile.get('board', DEFAULT_BOARD)
    ptab = ROOT / 'project' / board / 'ptab.json'
    images = verify_partition_ranges(firmware_dir, board, ptab)

    # 1. Build portable epd-app-sdk ZIP
    sdk_zip = output_dir / f'epd-app-sdk-{board}.zip'
    sdk_info = build_sdk(firmware_dir, output_zip=sdk_zip, nm=nm)

    # 2. Prepare sftool configs and verify every referenced binary exists
    sftool_param = firmware_dir / 'sftool_param.json'
    cfg = None
    preserve = None
    has_factory_fs = False
    extra_binaries = {}
    if sftool_param.is_file():
        cfg = json.loads(sftool_param.read_text(encoding='utf-8'))
        cfg.setdefault('write_flash', {})['verify'] = True
        bundled_paths = {meta['path'] for meta in images.values()}
        for entry in cfg['write_flash'].get('files', []):
            raw_path = str(entry.get('path', '')).replace('\\', '/')
            if raw_path.endswith('epd_waveform.bin') and 'wave_table' in images:
                norm_path = images['wave_table']['path']
            else:
                norm_path = raw_path
            entry['path'] = norm_path
            if 'fs_root' in norm_path:
                has_factory_fs = True
            if norm_path not in bundled_paths:
                candidate = (firmware_dir / norm_path).resolve()
                if not candidate.is_file():
                    raise FileNotFoundError(
                        f'sftool_param.json references missing image: {norm_path}')
                arc = norm_path.lstrip('./')
                if arc.startswith('..'):
                    arc = f'extra/{candidate.name}'
                    entry['path'] = arc
                extra_binaries[arc] = candidate
                bundled_paths.add(arc)
        if not has_factory_fs and 'fs_root' in images:
            images.pop('fs_root')
        preserve = json.loads(json.dumps(cfg))
        preserve['write_flash']['files'] = [
            f for f in preserve['write_flash'].get('files', [])
            if 'fs_root' not in str(f.get('path', ''))
        ]

    # 3. Package verified firmware ZIP
    fw_zip = output_dir / f'epd-firmware-{board}.zip'
    tmp_zip = fw_zip.with_suffix('.zip.tmp')
    public_images = {
        name: {k: v for k, v in meta.items() if k != 'source'}
        for name, meta in images.items()
    }
    manifest = {
        'release_format': 1,
        'board': board,
        'build_id': profile['build_id'],
        'platform_commit': profile.get('platform_commit', ''),
        'sdk_commit': profile.get('sdk_commit', ''),
        'has_factory_fs_image': has_factory_fs,
        'images': public_images,
        'sdk_zip': sdk_zip.name,
        'sdk_zip_sha256': sdk_info['zip_sha256'],
    }
    with ZipFile(tmp_zip, 'w', compression=ZIP_DEFLATED, compresslevel=6) as zf:
        for meta in images.values():
            zf.write(Path(meta['source']), arcname=meta['path'])
        for arc, src_path in extra_binaries.items():
            zf.write(src_path, arcname=arc)
        if cfg is not None:
            zf.writestr('sftool_param.json', json.dumps(cfg, indent=2) + '\n')
            zf.writestr('sftool_param_preserve_data.json', json.dumps(preserve, indent=2) + '\n')
        for extra in ('app-profile.json', 'epd_app_profile.h'):
            p = firmware_dir / extra
            if p.is_file():
                zf.write(p, arcname=extra)
        zf.writestr('release-manifest.json', json.dumps(manifest, ensure_ascii=False, indent=2) + '\n')
    tmp_zip.replace(fw_zip)
    manifest['firmware_zip'] = fw_zip.name
    manifest['firmware_zip_sha256'] = sha256_file(fw_zip)
    (output_dir / 'release-manifest.json').write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--firmware', type=Path, default=ROOT / 'project' / f'build_{DEFAULT_BOARD}')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--nm')
    args = parser.parse_args()
    result = bundle_release(args.firmware, args.output, nm=args.nm)
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
