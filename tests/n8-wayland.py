"""Exercise the Wave 4 layout clock, keyboard-accessible GL plot and PNG cache on private Wayland."""

import argparse
from contextlib import ExitStack
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

import benchmark


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=Path('build'))
    args = parser.parse_args()
    libdir = subprocess.check_output(['pkg-config', '--variable=libdir', 'cyllene'], text=True).strip()
    with TemporaryDirectory(prefix='n8-') as runtime, ExitStack() as stack:
        with benchmark.deadline('private desktop startup'):
            _, env = benchmark.desktop(stack, runtime)
        env.pop('LIBGL_ALWAYS_SOFTWARE')
        env.pop('DISPLAY')
        env.update(WAYLAND_DISPLAY='benchmark', GDK_BACKEND='wayland', GSK_RENDERER='gl',
                   GTK_IM_MODULE='wayland', LD_LIBRARY_PATH=libdir, G_DEBUG='fatal-criticals',
                   ASAN_OPTIONS='detect_leaks=0')
        for test in ('test-reading', 'test-rich-access', 'test-residency', 'test-navigation', 'test-presentation'):
            subprocess.run([args.build / test], env=env, check=True, timeout=45)


if __name__ == '__main__':
    main()
