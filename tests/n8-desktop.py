"""Offline N8 desktop checks. /usr/bin/python3 -IB tests/n8-desktop.py --help"""

import argparse
import os
from pathlib import Path
import subprocess
from tempfile import mkdtemp


def sandbox():
    tests = Path(__file__).resolve().parent
    root = tests.parent
    parser = argparse.ArgumentParser(description='Test a workspace Iocaste and its sibling renderer on an isolated desktop.')
    parser.add_argument('iocaste', nargs='?', type=Path, default=root / 'build/iocaste',
                        help='workspace executable (default: build/iocaste)')
    parser.add_argument('--reading', action='store_true', help='also require the Wave 4 reading-mode shortcut and UI')
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--keys-only', action='store_true', help='skip producer layout matrix')
    group.add_argument('--layout-only', action='store_true', help='skip keyboard scenarios')
    group.add_argument('--reading-only', action='store_true', help='only test Wave 4 reading mode')
    opts = parser.parse_args()
    if opts.layout_only and opts.reading:
        parser.error('--reading needs keyboard scenarios')
    modes = []
    if not opts.layout_only and not opts.reading_only:
        modes.append('keys')
    if not opts.keys_only and not opts.reading_only:
        modes.append('layout')
    if opts.reading or opts.reading_only:
        modes.append('reading')

    app = opts.iocaste.resolve()
    if not app.is_relative_to(root) or not app.is_file() or not os.access(app, os.X_OK):
        parser.error(f'expected an executable in {root}: {app}')
    renderer = app.with_name('iocaste-render')
    libdir = subprocess.check_output(['pkg-config', '--variable=libdir', 'cyllene'], text=True).strip()
    cyllene = Path(libdir) / 'libcyllene.so.0'
    for path in (renderer / 'math', cyllene):
        if not path.is_file():
            parser.error(f'missing {path}')
    out = Path(mkdtemp(dir=root / 'build', prefix='w4-n8-'))
    print(f'{app}\n{cyllene}\nCaptures: {out}', flush=True)
    # No host sockets or home. Only the fresh capture directory is writable on
    # the host. Keep the private session bus, but don't activate desktop portals.
    a11y = '/usr/share/dbus-1/services/org.a11y.Bus.service'
    args = ['/usr/bin/bwrap', '--unshare-all', '--die-with-parent', '--new-session',
            '--ro-bind', '/usr', '/usr', '--ro-bind', '/etc', '/etc',
            '--ro-bind', '/var/cache/fontconfig', '/var/cache/fontconfig',
            '--symlink', 'usr/bin', '/bin', '--symlink', 'usr/lib', '/lib',
            '--symlink', 'usr/lib', '/lib64', '--proc', '/proc', '--dev', '/dev',
            '--tmpfs', '/tmp', '--dir', '/tmp/.X11-unix', '--tmpfs', '/run', '--tmpfs', '/usr/share/jupyter/kernels',
            '--tmpfs', '/usr/share/dbus-1/services', '--ro-bind', a11y, a11y,
            '--bind', out, '/out', '--ro-bind', app, '/app/iocaste',
            '--ro-bind', renderer, '/app/iocaste-render', '--ro-bind', cyllene, '/app/libcyllene.so.0',
            '--ro-bind', tests / 'fixtures/m9-producers.ipynb', '/tests/m9-producers.ipynb']
    for script in ('benchmark.py', 'n8_ui.py', 'n8_checks.py'):
        args.extend(['--ro-bind', tests / script, '/tests/' + script])
    args.extend(['--chdir', '/tests', '/usr/bin/python3', '-Bu', '-c', 'import n8_checks; n8_checks.run()', *modes])
    os.execve(args[0], args, {'PATH': '/usr/bin', 'LANG': 'C.UTF-8'})


if __name__ == '__main__':
    sandbox()
