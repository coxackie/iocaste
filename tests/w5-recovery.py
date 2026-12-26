"""Opt-in, offline: python3 -IB tests/w5-recovery.py [--seconds 5|20|75] [--recrash | --interrupt-save]"""

import argparse
from concurrent.futures import ThreadPoolExecutor
from itertools import product, repeat
import json
import os
from pathlib import Path
import resource
import signal
import subprocess
import sys
import time


BUILD = Path('build/w5-safe')

RUNTIME = Path('/run/user/0')


def build(directory):

    rule = '''$(BUILD)/w5-recovery: tests/w5-recovery.c $(BUILD)/main.o $(GUI) $(MODEL) $(OUTPUT) $(MESH) | $(RENDERER)
\t$(CC) $(CPPFLAGS) $(CFLAGS) $(GUI_FLAGS) $(LDFLAGS) -Wl,--wrap=renameat2 -o $@ $^ $(LDLIBS) $(GUI_LIBS)
'''
    subprocess.run(['make', '-s', '-j4', '-f', 'Makefile', '-f', '-', f'BUILD={directory}',
                    directory / 'w5-recovery'],
                   input=rule, text=True, check=True, timeout=120)


def sandbox(case, options):
    seconds, kind, outcome, mode = case
    # Map only our own uid to 0 inside this user namespace: production draft
    # validation requires root-owned /run and /run/user, never the login's runtime.
    cmd = ['bwrap', '--unshare-user', '--uid', '0', '--gid', '0', '--unshare-net', '--unshare-pid',
           '--unshare-ipc', '--new-session', '--die-with-parent', '--dev', '/dev', '--proc', '/proc',
           '--ro-bind', '/usr', '/usr', '--ro-bind', '/etc', '/etc', '--ro-bind', '/var/cache/fontconfig', '/var/cache/fontconfig',
           '--symlink', 'usr/bin', '/bin', '--symlink', 'usr/lib', '/lib', '--symlink', 'usr/lib', '/lib64',
           '--tmpfs', '/usr/share/jupyter/kernels', '--tmpfs', '/tmp', '--tmpfs', '/run', '--dir', '/run/user',
           '--perms', '0700', '--dir', RUNTIME, '--perms', '0700', '--dir', '/tmp/home',
           '--ro-bind', options.cyllene, '/app/libcyllene.so.0', '--ro-bind', options.build / 'w5-recovery', '/app/editor',
           '--ro-bind', __file__, '/app/w5.py', '--chdir', '/tmp', 'python3', '-IB', '/app/w5.py',
           str(seconds), kind, outcome, mode]
    env = dict(PATH='/usr/bin', LANG='C.UTF-8', HOME='/tmp/home', TMPDIR='/tmp', LD_LIBRARY_PATH='/app',
               XDG_RUNTIME_DIR=str(RUNTIME), DBUS_SESSION_BUS_ADDRESS='disabled:', GSETTINGS_BACKEND='memory',
               GDK_BACKEND='broadway', BROADWAY_DISPLAY=':42', GTK_A11Y='none', GTK_IM_MODULE='gtk-im-context-simple',
               GIO_USE_VFS='local', G_DEBUG='fatal-criticals')
    status = subprocess.run(cmd, env=env, timeout=seconds + (55 if options.recrash else 40)).returncode
    cut = f'{mode} rename' if mode in ('before', 'after') else mode
    print(f'{seconds}s {kind} → crash {cut} → {outcome}:', 'PASS' if not status else f'FAIL ({status})', flush=True)
    return status != 0


def check(seconds, kind, outcome, mode):
    books = Path('/tmp/books')
    books.mkdir()
    original, copy = books / 'original.ipynb', books / 'copy.ipynb'
    text = '2 + 499xy' if kind == 'named' else f'# unsaved · {seconds}s {outcome}'
    env = dict(os.environ, W5_TEXT=text)
    args = ['/app/editor']
    expected = {}
    if kind == 'named':
        # N0 code500: the first edit (x) is explicitly saved, the second (y) is not.
        cells = [dict(cell_type='code', id=f'cell-{i}', source=[f'2 + {i}'], metadata={},
                      execution_count=None, outputs=[]) for i in range(500)]
        book = dict(nbformat=4, nbformat_minor=5, metadata={}, cells=cells)
        seed = books / 'seed.ipynb'
        expected[seed] = json.dumps(book).encode()
        seed.write_bytes(expected[seed])
        cells[-1]['source'][0] += 'x'
        expected[original] = json.dumps(book).encode()
        env['W5_ORIGINAL'] = str(original)
        args.append(seed)
    first = dict(env, W5_SECONDS=str(seconds))
    if mode in ('before', 'after'):
        first['W5_CUT'] = mode
    start = time.monotonic()
    dead = subprocess.run(args, env=first, timeout=seconds + 12)
    assert dead.returncode == -signal.SIGKILL and time.monotonic() - start >= seconds, dead
    if mode in ('before', 'after'):
        cells[-1]['source'][0] = text
        # At the last pre-rename instruction even O_TMPFILE has a name. The
        # recovery scan must neither offer nor sweep this complete stage.
        if mode == 'before':
            stage, = books.glob('.iocaste-*')
            expected[stage] = json.dumps(book).encode()
        else:
            expected[original] = json.dumps(book).encode()
    assert {p: p.read_bytes() for p in books.iterdir()} == expected, 'wrong disk bytes after death'
    drafts = RUNTIME / 'iocaste-drafts'
    record, = drafts.glob('*/record')
    if mode == 'twice':
        if kind == 'named':
            # Simulate an independent writer or deletion while the editor is down.
            if outcome == 'save':
                original.write_bytes(expected[seed])
                expected[original] = expected[seed]
            else:
                original.unlink()
                del expected[original]
        text += 'z'
        dead = subprocess.run(['/app/editor'], env=dict(env, W5_REEDIT=text, W5_RECORD=str(record)), timeout=15)
        assert dead.returncode == -signal.SIGKILL, dead
        assert list(drafts.glob('*/record')) == [record], 'lost or duplicated lease'
        assert {p: p.read_bytes() for p in books.iterdir()} == expected, 'disk changed during recovery'
        env['W5_TEXT'] = text
    if outcome == 'save':
        env['W5_SAVE_AS'] = str(copy)
    subprocess.run(['/app/editor'], env=env, timeout=15, check=True)
    assert not any(drafts.iterdir()), 'draft survived close'
    after = {p: p.read_bytes() for p in books.iterdir()}
    if outcome == 'save':
        saved = after.pop(copy)
        assert ''.join(json.loads(saved)['cells'][-1]['source']) == text, 'wrong saved source'
        if kind == 'named':
            cells[-1]['source'][0] = text
            assert saved == json.dumps(book).encode(), 'unexpected changes in recovered notebook bytes'
    assert after == expected, 'original changed or unexpected file'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, choices=(5, 20, 75), help='default: 20 and 75 in parallel')
    parser.add_argument('--build', type=Path, default=BUILD)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--recrash', action='store_true', help='edit and kill the recovered copy before final recovery')
    group.add_argument('--interrupt-save', action='store_true', help='kill named editors immediately before/after rename')
    options = parser.parse_args()
    seconds = options.seconds
    os.chdir(Path(__file__).resolve().parents[1])
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    libdir = subprocess.check_output(['pkg-config', '--variable=libdir', 'cyllene'], text=True).strip()
    options.cyllene = (Path(libdir) / 'libcyllene.so.0').resolve(strict=True)
    build(options.build)
    kinds = ('named',) if options.interrupt_save else ('named', 'untitled')
    modes = ('before', 'after') if options.interrupt_save else ('twice' if options.recrash else 'once',)
    cases = product([seconds] if seconds else (20, 75), kinds, ('save', 'discard'), modes)
    with ThreadPoolExecutor(max_workers=8) as pool:
        return int(sum(pool.map(sandbox, cases, repeat(options))) != 0)


if __name__ == '__main__':
    if __file__ != '/app/w5.py':
        sys.exit(main())
    with subprocess.Popen(['gtk4-broadwayd', '--unixsocket', '/tmp/web.socket', ':42']) as display:
        try:
            deadline = time.monotonic() + 5
            while not (RUNTIME / 'broadway43.socket').exists():
                if display.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError('Private Broadway display failed')
                time.sleep(.02)
            check(int(sys.argv[1]), *sys.argv[2:])
        finally:
            display.terminate()
            display.wait(timeout=3)
