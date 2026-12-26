# Iocaste · manual release checklist

**0.1.0 beta · publication requires approval.** Check that the source archive and installed package include `LICENSE` and the separate `LICENSE_BAKOMA` notice for the four unmodified fonts. The Arch recipe must declare both `GPL-3.0-only` and `LicenseRef-BaKoMa`. Review the README, limitations, examples and changelog, and confirm the repository and release approval separately.

Keep maintenance records and the independent AUR checkout under the ignored `.private/` directory. Back it up separately. Before tagging, compare `git ls-files` with `packaging/files` plus `.gitignore`. Check the actual archive as well: it uses the manifest, not Git's ignore rules.

## Source and tests

`make distcheck` creates `build/dist/iocaste-0.1.0.tar.gz` and its `.sha256` file, unpacks the archive, rebuilds it and compares bytes. GNU Make, GNU tar, coreutils and gzip suffice to package the sources. Review the sorted `packaging/files` allowlist when sources change. Never include private reports, generated recipes, drafts or user notebooks.

In a clean directory, verify `sha256sum -c iocaste-0.1.0.tar.gz.sha256`, extract it, then work in the extracted tree. Start with `make check` without a display or kernel. For the desktop, install the matching public Cyllene in a fresh test prefix first and set `PKG_CONFIG_PATH` and `LD_LIBRARY_PATH` as needed.

```sh
make -j4
make check-version check-gui
python3 -B tests/roundtrip.py build/iocaste-cli
python3 -B tests/install.py
desktop-file-validate data/io.github.coxackie.Iocaste.desktop
appstreamcli validate --no-net data/io.github.coxackie.Iocaste.metainfo.xml
make check-live KERNEL=python3
```

Optional Linux checks use the Cyllene selected by `pkg-config`, not a sibling checkout. After `make check-gui`, run `python3 -B tests/n8-wayland.py` for compositor-dependent cases and `python3 -IB tests/n8-desktop.py --reading` for isolated keyboard, accessibility and layout checks. These require headless Mutter, Xwayland, D-Bus and python-xlib; the desktop suite also needs Bubblewrap, Pillow and PyGObject with AT-SPI. Use `python3 -IB tests/w5-recovery.py --seconds 5` for a short isolated crash/recovery check on Broadway. Never send test input to the user's session.

Check Julia and R with their actual kernel IDs. The first beta requires no Lysithea installation or release. Record skipped configurations. Use a disposable notebook copy for the following desktop checks:

- Verify `io.github.coxackie.Iocaste` across the desktop file, D-Bus service, both icons, AppStream and **About Iocaste**. Check the version, license and project links. Launch a saved file from the file manager with no running instance, then open another. Expect one window per file and no extra blank notebook.
- Verify the README links, screenshot and `docs/oscillations.ipynb` in the source archive and staged documentation. Open the example offline and compare the formula and two curves with the screenshot.
- With no kernel, open `tests/fixtures/wave-6.ipynb`, navigate, search, fold sections, switch to Reading Mode and export a report. No cell should run. Check keyboard access and undo after moving a group of cells.
- Check equations, images, 3D rotation and fallback, light/dark themes, a narrow window, and a large notebook. Test on a real display as well as isolated GTK tests.
- Run, interrupt and restart a trusted kernel. Verify busy indicators, live controls, Save As, reopen and static results. Check draft recovery and external change conflicts on a disposable copy.

## Independent Arch package

Install public `cyllene` first. It provides `cyllene-public-api=0.1`; this is a capability of the same package, not a separate download. Check the minimum release and exact API marker with `pacman -T 'cyllene>=0.1.0' 'cyllene-public-api=0.1'` (no output on success). A private build can have the same version and SONAME but lack required symbols.

Use `make aur-local` then `makepkg -D build/aur-local --verifysource` and `makepkg -D build/aur-local` as a regular user. The template takes an exact release archive, not a working tree. No package build runs tests. Use a fresh destination; private archives can have identical names. Inspect the result, desktop file, helper and font permissions. Repeat with clean Arch dependencies before submission. Do not weaken isolation to make another distribution work.

## Manual AUR submission

Before the final build, update the changelog and confirm the release date and description in AppStream. Revalidate and repeat the archive checks. Only after approval, manually tag `v0.1.0` and attach the verified source archive and checksum. Never replace an existing tag or asset.

Generate the AUR files with `make aur` (default `REPO`: `https://github.com/coxackie/iocaste`). The source URL must use `/releases/download/v0.1.0/iocaste-0.1.0.tar.gz`. Compare the checksum with the published asset and run `makepkg -D build/aur --verifysource` with an empty source cache.

Compare `build/aur/` with the independent AUR checkout in `.private/aur/iocaste/`. Copy only `PKGBUILD`, `.SRCINFO` and `LICENSE` after review. `make aur` never edits that checkout or publishes anything. Submit manually **after Cyllene is available**. Increment `PKGREL` for packaging-only revisions. The rehearsal recipe and binaries are not release assets.
