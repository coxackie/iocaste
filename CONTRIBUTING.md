# Contributing to Iocaste

Start with the [user guide](docs/GUIDE.md) and [document guarantees and limits](docs/DEVELOPMENT.md#document-guarantees-and-limits). For a bug, [check existing issues](https://github.com/coxackie/iocaste/issues) and follow the [reporting guide](docs/DEVELOPMENT.md#report-an-issue). Discuss larger changes there before starting work.

## Develop and test

Use the [build dependencies](docs/INSTALL.md#build-from-source) for the part you’re changing. Run commands from the source root. Choose a fresh `BUILD` directory when switching compiler flags or dependencies.

**Notebook and storage changes** need no desktop, kernel or Cyllene. `make check` builds the headless CLI and runs the core tests. `make check-roundtrip` checks that editing one cell preserves the rest of each fixture, including saved results. Write test programs, fixtures and drivers in C23; keep kernel code in the selected kernel’s language.

```sh
make check
make check-roundtrip
make sanitize
```

**Desktop changes** require public [Cyllene](https://github.com/coxackie/cyllene) ≥ 0.1.0 (`public_api=0.1`). The offline GTK tests use `gtk4-broadwayd` for a private display. The last command checks a staged install and uninstall for changes to the installation layout or math renderer:

```sh
make -j4
make check-version check-gui
make check-install
```

For a focused GTK regression, build its test binary and use the isolated driver `build/broadway`, for example:

```sh
make build/test-gui
build/broadway build/test-gui -p /gui/markdown-math
```

- Never direct automated input at your desktop. For a manual check, close existing instances, run `build/iocaste docs/oscillations.ipynb` and use **Save As** to work on a disposable copy. Keep personal files out of `build/`: `make clean` removes it.
- [Live checks](docs/DEVELOPMENT.md#development-and-tests) are separate. Only run them deliberately with a trusted kernelspec and disposable profile. `make check-live KERNEL=python3` executes code with your permissions.

## Propose a change

Keep patches focused. Preserve offline editing, unknown notebook data and the separation between saved results and live kernel state. Add a small regression test or synthetic notebook where useful. Update the [guide](docs/GUIDE.md) and [changelog](CHANGELOG.md) for user-visible changes.

In a pull request to [Iocaste](https://github.com/coxackie/iocaste), describe the problem, the resulting behavior and the commands you ran. Report failures, skips and untested configurations. Review notebook metadata, outputs and logs before sharing. Don’t include private notebooks, drafts, connection files, credentials or license data.

## Source and packaging

Follow the [manual release checklist](packaging/README.md). Keep `packaging/files` in sync with public source inputs. `make distcheck` compares a source archive with one rebuilt from its contents; it doesn’t run application tests. Check the extracted tree and retain both the [GPL-3.0-only license](LICENSE) and the [separate BaKoMa font notice](data/bakoma/LICENSE_BAKOMA).

For this beta, use `0.2.0` in `VERSION` and the annotated tag `v0.2.0` after approval. Match the version and date in the changelog and AppStream metadata. The `iocaste` AUR recipe is maintained separately from Cyllene and uses the verified source archive. Packaging and publication are separate steps.
