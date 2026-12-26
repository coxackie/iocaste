"""Run GUI tests on an isolated GTK Broadway display with no TCP listener."""

from contextlib import suppress
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import time


def offline_environment(env, args):
    for name in ('IOC_LIVE_KERNEL', 'M3_LIVE', 'M4_LIVE', 'M5_REPLACE', 'M6_EXECUTE',
                 'IOC_M7', 'IOC_M7_PROFILE', 'IOC_M8_NOTEBOOK', 'IOC_M10_NOTEBOOK',
                 'IOC_M10_CHOICES', 'IOC_M10_SCIENCE'):
        env.pop(name, None)
    # A selector replaces the whole test suite. Only pass inputs for an
    # explicitly requested offline probe, never for the standard GTK gate.
    selected = {path for flag, path in zip(args, args[1:]) if flag == '-p'}
    if selected.intersection(('/m4/overlays', '/m4/scenes')):
        selected.add('/m4/notebook')
    for path, names in {
        '/m1/baseline': ('M1_DIR', 'M1_MODE', 'M1_SUITE'),
        '/m25/animation': ('M25_NOTEBOOK', 'M25_SAVE'),
        '/m3/notebook': ('M3_NOTEBOOK',),
        '/m4/notebook': ('M4_NOTEBOOK', 'M4_SNAPSHOTS'),
        '/m6/export-dialog': ('M6_PICKER',),
        '/m9/notebook': ('IOC_M9_NOTEBOOK',),
    }.items():
        if path not in selected:
            for name in names:
                env.pop(name, None)


with TemporaryDirectory(prefix='iocaste-display-') as runtime:
    env = dict(os.environ, XDG_RUNTIME_DIR=runtime, XDG_CONFIG_HOME=runtime,
               XDG_CACHE_HOME=runtime, GDK_BACKEND='broadway', BROADWAY_DISPLAY=':42',
               GTK_A11Y='none', GIO_USE_VFS='local', GSETTINGS_BACKEND='memory',
               G_DEBUG='fatal-criticals', DBUS_SESSION_BUS_ADDRESS='disabled:')
    env.pop('IOC_LOAD_FIXTURES', None)
    args = sys.argv[1:]
    live = args[0] == '--live'
    if live:
        _, kernel, *args = args
        if not kernel:
            raise SystemExit('--live requires a kernel ID')
        if kernel.lower() == 'lysithea' or 'wolfram' in kernel.lower():
            for comm in Path('/proc').glob('[0-9]*/comm'):
                with suppress(OSError):
                    if comm.read_text().strip() in ('WolframKernel', 'MathKernel'):
                        raise SystemExit('Another Wolfram kernel is already running')
        data = Path(env.get('XDG_DATA_HOME') or Path.home() / '.local/share')
        env.setdefault('JUPYTER_DATA_DIR', str(data / 'jupyter'))
        env.update(IOC_LIVE_KERNEL=kernel, JUPYTER_RUNTIME_DIR=runtime, TMPDIR=runtime)
    else:
        offline_environment(env, args)
    env['XDG_DATA_HOME'] = runtime
    env.setdefault('GTK_IM_MODULE', 'gtk-im-context-simple')
    for name in ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY'):
        env.pop(name, None)
    with subprocess.Popen(['gtk4-broadwayd', '--unixsocket', runtime + '/web.socket', ':42'],
                          env=env) as display:
        try:
            deadline = time.monotonic() + 5
            while not Path(runtime, 'broadway43.socket').exists():
                if display.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError('Broadway display did not start')
                time.sleep(0.02)
            result = subprocess.run(args, env=env, timeout=180 if live else 60)
            if live and not result.returncode and (
                    any(Path(runtime).glob('cyllene-*.json')) or any(Path(runtime).glob('ersa-*.json'))):
                raise RuntimeError('A kernel connection file survived shutdown')
            sys.exit(result.returncode)
        finally:
            display.terminate()
            display.wait(timeout=4)
