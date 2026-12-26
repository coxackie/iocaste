"""Private desktop and XTest input. Run via n8-desktop.py."""

import ctypes as ct
import json
import os
from contextlib import ExitStack, contextmanager
from importlib import import_module
from pathlib import Path
from tempfile import TemporaryDirectory
from time import monotonic, sleep

import gi
from PIL import Image
from Xlib import X, XK
from Xlib.ext import xtest

import benchmark as bench

gi.require_version('Atspi', '2.0')
Atspi = import_module('gi.repository.Atspi')
Gio = import_module('gi.repository.Gio')


def tree(node):
    node.clear_cache()
    yield node
    for i in range(node.get_child_count()):
        # A filtered list can shrink between these two AT-SPI calls.
        child = node.get_child_at_index(i)
        if child is not None:
            yield from tree(child)


def find(nodes, name=None, role=None):
    return next((n for n in nodes if (name is None or n.get_name() == name)
                 and (role is None or n.get_role_name() == role)), None)


def state(node, flag):
    return node.get_state_set().contains(flag)


def bounds(node):
    assert node is not None, 'missing AT-SPI component'
    r = node.get_extents(Atspi.CoordType.WINDOW)
    return r.x, r.y, r.width, r.height


def wait(label, check):
    end = monotonic() + 3
    while monotonic() < end:
        result = check()
        if result:
            return result
        sleep(0.06)
    raise AssertionError(f'timed out waiting for {label}')


class Desktop:
    def __init__(self, stack, home):
        self.home = Path(home)
        self.d, env = bench.desktop(stack, home)
        self.root = self.d.screen().root
        self.pid = self.d.intern_atom('_NET_WM_PID')
        self.title = self.d.intern_atom('_NET_WM_NAME')
        env.update(GTK_A11Y='atspi', DBUS_SESSION_BUS_ADDRESS=f'unix:path={home}/mutter-bus',
                   G_DEBUG='fatal-criticals', ADW_DEBUG_COLOR_SCHEME='prefer-light', LD_LIBRARY_PATH='/app',
                   IOCASTE_DISABLE_RECOVERY='1')
        os.environ.update(env)

        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION)
        address, = self.bus.call_sync('org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Bus', 'GetAddress',
                                      None, None, Gio.DBusCallFlags.NONE, 3000).unpack()
        os.environ['AT_SPI_BUS_ADDRESS'] = env['AT_SPI_BUS_ADDRESS'] = address
        self.desktop = Atspi.get_desktop(0)
        config = self.home / 'large/gtk-4.0'
        config.mkdir(parents=True)
        (config / 'settings.ini').write_text('[Settings]\ngtk-font-name=Adwaita Sans 14\n')
        self.themes = {'light': env, 'large': dict(env, XDG_CONFIG_HOME=str(config.parent)),
                       'dark': dict(env, ADW_DEBUG_COLOR_SCHEME='prefer-dark'),
                       'high-contrast': dict(env, ADW_DEBUG_HIGH_CONTRAST='1')}
        self.x11 = ct.CDLL('libX11.so.6')
        self.x11.XOpenDisplay.restype = ct.c_void_p
        self.display = ct.c_void_p(self.x11.XOpenDisplay(env['DISPLAY'].encode()))
        assert self.display
        stack.callback(self.x11.XCloseDisplay, self.display)

    @contextmanager
    def open(self, name, data, theme='light'):
        book = self.home / (name + '.ipynb')
        book.write_text(json.dumps(data))
        with bench.deadline(name), bench.process(['/app/iocaste', book], self.themes[theme]) as proc:
            self.proc = proc
            self.win = bench.painted_window(self.root, self.pid, proc)
            self.win.set_input_focus(X.RevertToParent, X.CurrentTime)
            self.d.sync()
            wait(book.name, lambda: self.win.get_full_text_property(self.title) == book.name)
            assert '/app/libcyllene.so.0' in Path(f'/proc/{proc.pid}/maps').read_text()
            self.app = wait('AT-SPI application', lambda: self.application(proc.pid))
            self.resize(920, 700)
            try:
                yield
            except AssertionError:
                if proc.poll() is None:
                    self.shot(f'failed-{name}-{theme}')
                raise
            assert proc.poll() is None, proc.returncode
            print('PASS', name, theme)

    def application(self, pid):
        self.desktop.clear_cache()
        for i in range(self.desktop.get_child_count()):
            app = self.desktop.get_child_at_index(i)
            if app.get_process_id() == pid:
                return app

    def window_actions(self):
        owner = self.win.get_full_text_property(self.d.intern_atom('_GTK_UNIQUE_BUS_NAME'))
        path = self.win.get_full_text_property(self.d.intern_atom('_GTK_WINDOW_OBJECT_PATH'))
        assert owner and path, 'missing private GTK window action group'
        actions, = self.bus.call_sync(owner, path, 'org.gtk.Actions', 'List', None, None, 0, 3000).unpack()
        return actions

    def resize(self, width, height):
        self.win.configure(x=0, y=0, width=width, height=height)
        self.d.sync()
        sleep(0.45)
        g = self.win.get_geometry()
        assert (g.x, g.y, g.width, g.height) == (0, 0, width, height)

    def shot(self, name):
        assert self.proc.poll() is None
        size = self.win.get_geometry()
        width, height = size.width, size.height
        for child in self.root.query_tree().children:
            if child.get_attributes().map_state == X.IsViewable:
                r = child.get_geometry()
                width = max(width, min(1280, r.x + r.width))
                height = max(height, min(960, r.y + r.height))
        image = self.root.get_image(0, 0, width, height, X.ZPixmap, 0xffffffff)
        rgb = Image.frombytes('RGB', (width, height), image.data, 'raw', 'BGRX')
        rgb.save(f'/out/{name}-{size.width}x{size.height}.png')
        return rgb

    def pointer(self, target, button=0, ctrl=False, shift=False):
        # AT-SPI reports GTK coordinates including the client-side frame.
        vx, vy, vw, vh = bounds(self.expect(None, 'scroll pane'))
        inset = (self.win.get_geometry().width - vw) // 2 - vx
        x, y, w, h = bounds(target)
        cx, cy = x + w // 2, y + h // 2
        assert vx <= cx < vx + vw and vy <= cy < vy + vh, (target.get_name(), 'outside notebook', cx, cy)
        mask = (X.ControlMask if ctrl else 0) | (X.ShiftMask if shift else 0)
        self.x11.XkbLockModifiers(self.display, 0x100, mask, mask)
        self.x11.XSync(self.display, 0)
        try:
            assert self.root.query_pointer().mask == mask, target.get_name()
            xtest.fake_input(self.d, X.MotionNotify, x=cx + inset, y=cy + inset)
            self.d.sync()
            sleep(0.12)
            if button:
                xtest.fake_input(self.d, X.ButtonPress, button)
                xtest.fake_input(self.d, X.ButtonRelease, button)
                self.d.sync()
        finally:
            self.x11.XkbLockModifiers(self.display, 0x100, mask, 0)
            self.x11.XSync(self.display, 0)
        sleep(0.15)

    def key(self, chord):
        assert self.proc.poll() is None
        *mods, key = chord.split('+')
        masks = {'Alt': X.Mod1Mask, 'Ctrl': X.ControlMask, 'Shift': X.ShiftMask}
        mask = sum(masks[m] for m in mods)
        code = self.d.keysym_to_keycode(XK.string_to_keysym(key))
        assert code, chord
        # As in n1-wave2, rootful Xwayland needs XKB locks for XTest chords.
        self.x11.XkbLockModifiers(self.display, 0x100, mask, mask)
        self.x11.XSync(self.display, 0)
        try:
            assert self.root.query_pointer().mask == mask, chord
            xtest.fake_input(self.d, X.KeyPress, code)
            xtest.fake_input(self.d, X.KeyRelease, code)
            self.d.sync()
        finally:
            self.x11.XkbLockModifiers(self.display, 0x100, mask, 0)
            self.x11.XSync(self.display, 0)
        sleep(0.03 if len(key) == 1 and not mods else 0.2)

    def nodes(self):
        return tree(self.app)

    def expect(self, name, role=None):
        return wait(f'{role or "widget"} {name!r}', lambda: find(self.nodes(), name, role))

    def focused(self, name=None, role=None, description=''):
        def check():
            nonlocal actual
            node = next((n for n in self.nodes() if state(n, Atspi.StateType.FOCUSED)), None)
            if node is None:
                actual = None
                return None
            actual = node.get_name(), node.get_role_name(), node.get_description()
            if ((name is None or actual[0] == name) and (role is None or actual[1] == role)
                    and description in actual[2]):
                return node

        actual = None
        try:
            return wait(f'focus {(name, role, description)}', check)
        except AssertionError as e:
            raise AssertionError(f'{e}; actual: {actual}') from e

    def press(self, chord, *args, **kwargs):
        self.key(chord)
        return self.focused(*args, **kwargs)


@contextmanager
def desktop():
    if Path(__file__).resolve() != Path('/tests/n8_ui.py'):
        raise RuntimeError('Launch with tests/n8-desktop.py, not directly')
    with TemporaryDirectory(prefix='n8-') as home, ExitStack() as stack:
        with bench.deadline('private desktop'):
            ui = Desktop(stack, home)
        yield ui
