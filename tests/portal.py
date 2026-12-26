"""Exercise GTK's external file chooser, with real cancellation on a private display.

Run from iocaste/ after building build/test-gui. Requires the desktop benchmark
prerequisites plus xdg-desktop-portal and xdg-desktop-portal-gtk.
"""

from contextlib import ExitStack
import subprocess
from tempfile import TemporaryDirectory
from time import sleep

from Xlib import X, XK
from Xlib.ext import xtest

from benchmark import ROOT, deadline, desktop, process


def check(stack, runtime):
    display, env = desktop(stack, runtime)
    env.update(XDG_CURRENT_DESKTOP='GTK', DBUS_SESSION_BUS_ADDRESS=f'unix:path={runtime}/mutter-bus',
               DBUS_SYSTEM_BUS_ADDRESS='disabled:')
    for name in ('xdg-desktop-portal-gtk', 'xdg-desktop-portal'):
        service = stack.enter_context(process([f'/usr/lib/{name}'], env))
        sleep(0.6)
        if service.poll() is not None:
            raise RuntimeError(f'{name} did not start')

    # Only the portal backend uses X11. Never send input to the caller's desktop.
    libdir = subprocess.check_output(['pkg-config', '--variable=libdir', 'cyllene'], text=True).strip()
    client = dict(env, WAYLAND_DISPLAY='benchmark', GDK_BACKEND='wayland', GDK_DEBUG='portals',
                  LD_LIBRARY_PATH=libdir)
    args = [ROOT / 'build/test-gui', '-p', '/gui/cancel-picker', '-p', '/gui/read-only']
    dismissed = []
    titles = ['Open Notebook', 'Save Notebook to a New File']
    title_atom = display.intern_atom('_NET_WM_NAME')
    with process(args, client, cwd=ROOT) as test:
        while test.poll() is None:
            for win in display.screen().root.query_tree().children:
                if win.get_attributes().map_state != X.IsViewable:
                    continue
                title = win.get_full_text_property(title_atom)
                if title not in titles or title in dismissed:
                    continue
                sleep(0.2)
                win.set_input_focus(X.RevertToParent, X.CurrentTime)
                for event in (X.KeyPress, X.KeyRelease):
                    xtest.fake_input(display, event, display.keysym_to_keycode(XK.XK_Escape))
                display.sync()
                dismissed.append(title)
            sleep(0.03)
        if test.returncode or dismissed != titles:
            raise SystemExit(f'test-gui exited {test.returncode}; portal dialogs: {dismissed}')
    print('Dismissed via external GTK portal:', *dismissed, sep='\n')


if __name__ == '__main__':
    with TemporaryDirectory(prefix='iocaste-portal-') as runtime, ExitStack() as stack:
        with deadline('private GTK portal'):
            check(stack, runtime)
