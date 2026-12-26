"""Compare whole edited notebooks with exact numbers. No kernel or Python packages."""

import argparse
from decimal import Decimal
import json
from pathlib import Path
from shutil import copyfile
import subprocess
from tempfile import TemporaryDirectory


def read(path):
    return json.loads(path.read_bytes(), parse_float=Decimal)


def check(editors, path, directory):
    expected = read(path)
    index = next(i for i, cell in enumerate(expected['cells'])
                 if cell['cell_type'] in ('code', 'markdown', 'raw'))
    cell = expected['cells'][index]
    for step, editor in enumerate(editors):
        original = path.read_bytes()
        text = f'λ = "quoted"\r\nedit {step}\n'
        cell['source'] = text.splitlines(keepends=True) if isinstance(cell['source'], list) else text
        target = directory / f'{step}.ipynb'
        subprocess.run([editor, 'edit', path, str(index), text, target], check=True)
        assert path.read_bytes() == original, path
        assert read(target) == expected, (editor, path)
        path = target


def build_ersa(checkout, directory):
    # Keep Cargo metadata, the test driver and any lockfile changes out of both source trees.
    manifest = directory / 'Cargo.toml'
    manifest.write_text(f'''[package]
name = "ersa-edit"
version = "0.0.0"
edition = "2024"
[dependencies]
ersa = {{ path = {json.dumps(str(checkout.resolve()))}, default-features = false }}
[profile.dev]
debug = false
''')
    copyfile(checkout / 'Cargo.lock', directory / 'Cargo.lock')
    (directory / 'src').mkdir()
    copyfile(Path(__file__).with_name('ersa-edit.rs'), directory / 'src/main.rs')
    target = directory / 'target'
    subprocess.run(['cargo', 'build', '--offline', '--manifest-path', manifest,
                    '--target-dir', target], check=True)
    return str(target / 'debug/ersa-edit')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ersa', type=Path, help='optional Ersa checkout to test in both directions')
    parser.add_argument('iocaste')
    parser.add_argument('extra', nargs='*', type=Path, help='additional notebooks')
    args = parser.parse_args()
    fixtures = sorted(Path(__file__).with_name('fixtures').glob('*.ipynb'))
    with TemporaryDirectory() as scratch:
        runs = [[args.iocaste]]
        if args.ersa:
            peer = build_ersa(args.ersa, Path(scratch))
            runs = [[args.iocaste, peer, args.iocaste], [peer, args.iocaste, peer]]
        for editors in runs:
            for path in fixtures + args.extra:
                with TemporaryDirectory() as directory:
                    check(editors, path, Path(directory))
            label = ' -> '.join(Path(e).name for e in editors)
            print(f'{label}: {len(fixtures) + len(args.extra)} notebooks passed')


if __name__ == '__main__':
    main()
