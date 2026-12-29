"""Check a staged desktop install and sandboxed math without launching a kernel."""

from configparser import ConfigParser
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree


APP_ID = 'io.github.coxackie.Iocaste'


with TemporaryDirectory(prefix='iocaste-install-') as tmp:
    build = Path(tmp) / 'bin'  # A build directory named bin is not an installation.
    stage = Path(tmp) / 'stage'
    prefix = stage / 'opt/iocaste'
    make = ['make', '-s', f'BUILD={build}', f'DESTDIR={stage}', 'PREFIX=/opt/iocaste']
    # Changing the library directory at install time must update an existing build.
    subprocess.run([*make, str(build / 'iocaste')], check=True)
    make.append('LIBDIR=/opt/iocaste/lib64')
    subprocess.run([*make, 'install', str(build / 'test-gui')], check=True)
    version = subprocess.check_output([prefix / 'bin/iocaste', '--version'], env=dict(os.environ, GDK_BACKEND='none'))
    assert version == b'Iocaste ' + Path('VERSION').read_bytes().strip() + b'\n'
    for source, directory in [(f'data/{APP_ID}.desktop', 'applications'),
                              (f'data/{APP_ID}.svg', 'icons/hicolor/scalable/apps'),
                              (f'data/{APP_ID}-symbolic.svg', 'icons/hicolor/symbolic/apps'),
                              (f'data/{APP_ID}.metainfo.xml', 'metainfo'),
                              ('LICENSE', 'licenses/iocaste'),
                              ('data/bakoma/LICENSE_BAKOMA', 'licenses/iocaste'),
                              ('README.md', 'doc/iocaste'), ('CHANGELOG.md', 'doc/iocaste'),
                              ('CONTRIBUTING.md', 'doc/iocaste'), ('packaging/README.md', 'doc/iocaste/packaging')]:
        assert (prefix / 'share' / directory / Path(source).name).read_bytes() == Path(source).read_bytes()

    share = prefix / 'share'
    for guide in ('INSTALL.md', 'GUIDE.md', 'OUTPUTS.md', 'DEVELOPMENT.md', 'oscillations.ipynb',
                  'oscillations.webp', 'report.ipynb'):
        assert (share / 'doc/iocaste/docs' / guide).read_bytes() == (Path('docs') / guide).read_bytes()
    for notice in ('LICENSE', 'data/bakoma/LICENSE_BAKOMA'):
        assert (share / 'doc/iocaste' / notice).read_bytes() == Path(notice).read_bytes()
    entries = ConfigParser(interpolation=None)
    entries.read([share / f'applications/{APP_ID}.desktop', share / f'dbus-1/services/{APP_ID}.service'])
    desktop, service = entries['Desktop Entry'], entries['D-BUS Service']
    assert desktop['Icon'] == service['Name'] == APP_ID
    assert desktop['Exec'] == 'iocaste %F' and desktop['MimeType'] == 'application/x-ipynb+json;'
    assert desktop.getboolean('DBusActivatable') and desktop.getboolean('StartupNotify')
    assert service['Exec'] == '"/opt/iocaste/bin/iocaste" --gapplication-service'
    metadata = ElementTree.parse(share / f'metainfo/{APP_ID}.metainfo.xml')
    assert metadata.findtext('id') == APP_ID and metadata.findtext('name') == desktop['Name']
    assert metadata.findtext('launchable[@type="desktop-id"]') == APP_ID + '.desktop'
    assert metadata.findtext('provides/binary') == 'iocaste'
    assert metadata.findtext('project_license') == 'GPL-3.0-only'
    assert metadata.find('releases/release').get('version') == Path('VERSION').read_text().strip()

    # Exercise the same preview in both layouts, beside the matching executable.
    installed = Path(shutil.copy2(build / 'test-gui', prefix / 'bin'))
    for test in (build / 'test-gui', installed):
        subprocess.run([sys.executable, 'tests/broadway.py', test, '-p', '/gui/markdown-math'], check=True)
    installed.unlink()
    keep = prefix / 'lib64/iocaste/fonts/other.ttf'
    keep.touch()
    subprocess.run([*make, 'uninstall'], check=True)
    assert [p for p in stage.rglob('*') if p.is_file() or p.is_symlink()] == [keep]
