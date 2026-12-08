"""Run the W3C CLREQ & UAX #14 typography and wire-protocol host test suite."""
import os
from pathlib import Path
import runpy
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TESTS = HERE.parent
READER = ROOT / 'modules/common/reader'
FONT = ROOT / 'components/compute_reader_font'


def main():
    compiler = runpy.run_path(str(TESTS / 'reader_prefetch/cache_run.py'))['compiler_environment']
    cc, env = compiler(os.environ.get('CC'))
    with tempfile.TemporaryDirectory(prefix='books-w3c-typo-') as directory:
        build = Path(directory)
        exe = build / ('typography.exe' if os.name == 'nt' else 'typography')
        includes = [READER / 'compute/include', FONT / 'include']
        sources = [
            HERE / 'typography.c',
            READER / 'compute/reader_kernel.c',
            READER / 'compute/reader_page.c',
            READER / 'compute/reader_wire.c',
            FONT / 'compute_reader_font.c',
        ]
        if Path(cc).stem.lower() == 'cl':
            flags = ['/nologo', '/std:c11', '/utf-8', '/W4', '/WX', '/wd4201', '/wd4244',
                     '/Od', '/RTC1', '/D_CRT_SECURE_NO_WARNINGS',
                     *(f'/I{p}' for p in includes), *sources, f'/Fe{exe}']
        else:
            flags = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                     *(f'-I{p}' for p in includes), *sources, '-lm', '-o', exe]
        subprocess.run([cc, *flags], cwd=build, env=env, check=True, timeout=60)
        subprocess.run([exe, ROOT / 'font/MiSans-Normal.ttf'], cwd=build, env=env, check=True, timeout=30)


if __name__ == '__main__':
    main()
