"""Iocaste desktop probes: make build/test-gui, then python3 -B tests/benchmark.py --probe simple

Requires python-xlib, dbus-daemon, headless Mutter and Xwayland. The offline
load probes generate disposable notebooks with Pillow. Only python and
replacements launch a live python3 kernel.
"""

import argparse
import base64
import io
import json
import os
import signal
import socket
import struct
import subprocess
from contextlib import ExitStack, closing, contextmanager, suppress
from pathlib import Path
from tempfile import TemporaryDirectory
from time import sleep

ROOT = Path(__file__).resolve().parents[1]

BOOKS = ('code100.ipynb', 'code500.ipynb', 'png40.ipynb')
SETTLE = 3


@contextmanager
def process(args, env, cwd=None, **kwargs):
    proc = subprocess.Popen(args, env=env, cwd=cwd or env['HOME'], start_new_session=True, **kwargs)
    try:
        yield proc
    finally:
        if proc.poll() is None:
            with suppress(ProcessLookupError):
                os.killpg(proc.pid, signal.SIGTERM)
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait(timeout=3)


@contextmanager
def deadline(label):
    # Also bound blocking reads from -displayfd and synchronous Xlib calls.
    def expired(signum, frame):
        raise TimeoutError(f'Timed out: {label}')

    previous = signal.signal(signal.SIGALRM, expired)
    signal.alarm(15)
    try:
        yield
    finally:
        signal.alarm(0)
        signal.signal(signal.SIGALRM, previous)


def desktop(stack, runtime):
    from Xlib import display, xauth

    # Allowlist rather than inheriting display, bus, input or toolkit settings.
    env = {
        'PATH': os.defpath, 'HOME': runtime, 'TMPDIR': runtime, 'XDG_RUNTIME_DIR': runtime,
        'LANG': 'C.UTF-8', 'GSETTINGS_BACKEND': 'memory', 'GIO_USE_VFS': 'local',
        'LIBGL_ALWAYS_SOFTWARE': '1', 'GTK_A11Y': 'none',
    }

    def start(args, endpoint):
        server = stack.enter_context(process(args, env))
        while not Path(runtime, endpoint).is_socket():
            if server.poll() is not None:
                raise RuntimeError(f'{args[0]} exited during startup: {server.returncode}')
            sleep(0.02)

    bus = f'unix:path={runtime}/mutter-bus'
    start(['dbus-daemon', '--session', '--nofork', f'--address={bus}'], 'mutter-bus')
    env['DBUS_SESSION_BUS_ADDRESS'] = bus
    start(['mutter', '--headless', '--no-x11', '--wayland-display=benchmark',
           '--virtual-monitor=1280x960'], 'benchmark')

    # A local Xauthority record with an empty display number matches the server's
    # dynamically allocated display. Never read the user's Xauthority file.
    auth = Path(runtime, 'Xauthority')
    with auth.open('wb') as f:
        f.write(struct.pack('>H', xauth.FamilyLocal))
        for field in (socket.gethostname().encode(), b'', b'MIT-MAGIC-COOKIE-1', os.urandom(16)):
            f.write(struct.pack('>H', len(field)) + field)
    os.environ['XAUTHORITY'] = env['XAUTHORITY'] = str(auth)
    xserver = stack.enter_context(process(
        ['Xwayland', '-geometry', '1280x960', '-shm', '-noreset', '-nolisten', 'tcp',
         '-auth', auth, '-displayfd', '1'], dict(env, WAYLAND_DISPLAY='benchmark'),
        stdout=subprocess.PIPE))
    with xserver.stdout as pipe:
        number = pipe.readline().strip()
    if not number.isdigit() or xserver.poll() is not None:
        raise RuntimeError('Xwayland did not provide a private display')
    name = ':' + number.decode('ascii')
    d = stack.enter_context(closing(display.Display('unix/' + name)))
    root = d.screen().root
    size = root.get_geometry()
    if (size.width, size.height) != (1280, 960):
        raise RuntimeError('Unexpected private screen size')
    root.warp_pointer(1250, 950)
    d.sync()
    env.update(DISPLAY=name, GDK_BACKEND='x11', GSK_RENDERER='cairo', GDK_SCALE='1',
               GDK_DPI_SCALE='1', GTK_IM_MODULE='gtk-im-context-simple',
               DBUS_SESSION_BUS_ADDRESS='disabled:')
    return d, env


def painted_window(root, pid_atom, proc):
    from Xlib import X, Xatom

    while proc.poll() is None:
        for win in root.query_tree().children:
            if win.get_attributes().map_state != X.IsViewable:
                continue
            size = win.get_geometry()
            if size.width < 640 or size.height < 480:
                continue
            owner = win.get_full_property(pid_atom, Xatom.CARDINAL)
            if not owner or owner.value[0] != proc.pid:
                continue
            # Sample the same header strip, not the different welcome/document bodies.
            image = win.get_image(32, 12, 600, 56, X.ZPixmap, 0xffffffff)
            if len(set(image.data[::4])) > 32:
                return win
        sleep(0.003)
    raise RuntimeError(f'{proc.args} exited before paint: {proc.returncode}')


def workloads(runtime):
    """Generate the three load-probe notebooks in a disposable directory."""
    from PIL import Image, ImageDraw
    for name, n in zip(BOOKS, (100, 500, 40)):
        cells = []
        for i in range(n):
            cell = dict(cell_type='code', id=f'cell-{i}', source=[f'2 + {i}'],
                        metadata={}, execution_count=None, outputs=[])
            if name == 'png40.ipynb':
                image = Image.new('RGBA', (1024, 768), (i * 39 % 256, 109, 191, 255))
                ImageDraw.Draw(image).line((0, 0, 1024, 768), fill=(231, 201, 85, 255), width=5)
                stream = io.BytesIO()
                image.save(stream, format='PNG')
                data = {'image/png': base64.b64encode(stream.getvalue()).decode(),
                        'text/plain': [f'fallback {i}']}
                cell.update(execution_count=i + 1, outputs=[dict(output_type='display_data', metadata={}, data=data)])
            cells.append(cell)
        book = dict(cells=cells, metadata={}, nbformat=4, nbformat_minor=5)
        Path(runtime, name).write_text(json.dumps(book, indent=1, sort_keys=True) + '\n')
    return Path(runtime)


def probe(env, mode, runtime):
    if mode in ('python', 'replacements'):
        env.update(IOC_LIVE_KERNEL='python3', JUPYTER_RUNTIME_DIR=runtime)
        test = '/live/python-responsiveness'
        if mode == 'replacements':
            env.update(WAYLAND_DISPLAY='benchmark', GDK_BACKEND='wayland', GSK_RENDERER='gl',
                       G_DEBUG='fatal-criticals', M5_REPLACE='1')
            env.pop('LIBGL_ALWAYS_SOFTWARE')
            test = '/probe/replacements'
    else:
        env['IOC_LOAD_FIXTURES'] = str(workloads(runtime))
        if mode != 'simple':
            env.update(WAYLAND_DISPLAY='benchmark', GDK_BACKEND='wayland', GTK_IM_MODULE=mode)
        test = '/probe/load'
    print(f"{env['GDK_BACKEND']}, GTK_IM_MODULE={env['GTK_IM_MODULE']}", flush=True)
    env['LD_LIBRARY_PATH'] = subprocess.check_output(['pkg-config', '--variable=libdir', 'cyllene'], text=True).strip()
    with process([ROOT / 'build/test-gui', '-p', test], env, cwd=ROOT) as proc:
        if proc.wait(timeout=90):
            raise SystemExit(f'Probe exited with status {proc.returncode}')
    if any(Path(runtime).glob('cyllene-*.json')):
        raise RuntimeError('A kernel connection file survived shutdown')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--probe', required=True, choices=('simple', 'wayland', 'ibus', 'python', 'replacements'),
                        help='run an offline load probe or a live Python probe')
    args = parser.parse_args()
    if not (ROOT / 'build/test-gui').is_file():
        parser.error('missing build/test-gui; run make build/test-gui first')
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    with TemporaryDirectory(prefix='iocaste-bench-') as runtime, ExitStack() as stack:
        with deadline('private desktop startup'):
            _, env = desktop(stack, runtime)
        probe(env, args.probe, runtime)


if __name__ == '__main__':
    main()
