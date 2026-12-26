"""Test or demonstrate a trusted Lysithea checkout, without installing a kernelspec."""

import argparse
from contextlib import ExitStack
import importlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory


def private_display(build, notebook, kernel):
    # Viewerless Broadway throttles frames and can abort long GTK tests with
    # duplicate submission warnings. Run a real compositor in the test namespace.
    import benchmark

    with TemporaryDirectory(prefix='m10-wl-') as tmp, ExitStack() as stack:
        with benchmark.deadline('private desktop startup'):
            _, env = benchmark.desktop(stack, tmp)
        env.pop('DISPLAY')
        env.update(WAYLAND_DISPLAY='benchmark', GDK_BACKEND='wayland', GTK_IM_MODULE='wayland',
                   G_DEBUG='fatal-criticals', XDG_CACHE_HOME=tmp, XDG_CONFIG_HOME=tmp, XDG_DATA_HOME=tmp,
                   HOME=os.environ['HOME'], JUPYTER_PATH=os.environ['JUPYTER_PATH'], JUPYTER_RUNTIME_DIR=tmp,
                   IOC_LIVE_KERNEL=kernel, IOC_M10_NOTEBOOK=str(notebook),
                   IOC_M10_CHOICES=str(notebook.with_name('widgets-choices.ipynb')))
        if 'LD_LIBRARY_PATH' in os.environ:
            env['LD_LIBRARY_PATH'] = os.environ['LD_LIBRARY_PATH']
        subprocess.run([build / 'test-gui'], env=env, timeout=70, check=True)
        if any(Path(tmp).glob('cyllene-*.json')):
            raise RuntimeError('Connection file survived shutdown')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('lysithea', type=Path, help='trusted Lysithea source directory')
    parser.add_argument('--build', type=Path, default=Path('build'))
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--run', action='store_true', help='run licensed GTK checks on private Wayland')
    mode.add_argument('--private-display', action='store_true', help=argparse.SUPPRESS)
    mode.add_argument('--demo', action='store_true', help='open disposable copies of the M10 notebooks')
    args = parser.parse_args()
    tests = args.lysithea.resolve(strict=True) / 'tests'
    notebook = tests / 'widgets-m10.ipynb'
    local = Path(__file__).resolve().parent
    build = args.build.resolve(strict=True)
    choices = tests / 'widgets-choices.ipynb'
    if not notebook.is_file() or not choices.is_file():
        parser.error('M10 examples not found in the supplied checkout')
    sys.path.insert(0, str(tests))
    live = importlib.import_module('live')
    if args.private_display:
        if list(live.running_kernels()):
            raise SystemExit('Another Wolfram kernel is already running.')
        private_display(build, notebook, live.KERNEL)
        return
    if args.run:
        headless = importlib.import_module('headless')
        result = headless.run([sys.executable, '-B', str(Path(__file__).resolve()), '/tmp/lysithea',
                               '--private-display', '--build', str(build)], checkout=True, private_pid=True)
        print(result.stdout, end='')
        result.check_returncode()
        return

    if list(live.running_kernels()):
        raise SystemExit('Close other Wolfram kernels before testing the checkout.')
    with TemporaryDirectory(prefix='iocaste-m10-') as tmp:
        # Keep both the launcher and its spec alive until this application exits.
        live.stage(None, Path(tmp))
        paths = [shutil.copy(src, tmp) for src in (local / 'fixtures/m10a-python.ipynb', notebook, choices)]
        print('Temporary example copies: use Save As outside', tmp, 'to keep changes.', flush=True)
        subprocess.run([build / 'iocaste', *paths], check=True)


if __name__ == '__main__':
    main()
