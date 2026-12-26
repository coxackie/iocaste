# Changelog

## 0.1.0 — First public beta (2026-12-26)

Earlier higher-numbered local builds were private snapshots, not public releases.

- Open, edit, search and save local Jupyter nbformat 4 notebooks without a running kernel. Read saved results, preview Markdown and math, and export standalone HTML reports.
- Verify the file on disk even when saving without edits. Preserve owner, group and ordinary permissions on replacement, or refuse the save and keep the original intact.
- Run trusted code in local Jupyter kernels through [Cyllene](https://github.com/coxackie/cyllene). Use completion, inspection, optional input and history, and a subset of Jupyter Widgets v2.
- View images, paused GIF/APNG animations and supported Plotly 3D figures natively. Unsupported representations remain in the notebook.
- Include SVG-only plots and Markdown attachments in HTML reports as static PNG images.
- Let sandboxed math previews finish safely when a cell changes or the last window closes. A five-second deadline also covers formulas in HTML exports.
- Build the desktop or headless tools from source. Both support `--version`. Desktop builds require Cyllene ≥ 0.1.0 with `public_api=0.1` in `cyllene.pc`.
- Find **About Iocaste** in the main menu. The desktop keeps the purple notebook icon and adds a symbolic icon and AppStream metadata.
- Install and uninstall the desktop with GNU Make, including its isolated math helper and private fonts. `PREFIX`, `LIBDIR` and `DESTDIR` are supported. The [packaging guide](packaging/README.md) covers the source archive and independent `iocaste` AUR recipe.

### Moving from a private build

Save your work and close old instances first. The desktop ID changes from `org.iocaste.Notebook` to `io.github.coxackie.Iocaste`. The `iocaste` command, notebook files and draft location are unchanged. See [upgrade instructions](docs/INSTALL.md#upgrading-from-an-older-build) for package versus manual removal, stale pins and file associations.

Kernel IDs are separate from the desktop ID. Iocaste does not remap them automatically. To change an unavailable selection, [choose an installed kernel](docs/GUIDE.md#running-code) and save the notebook.

Iocaste is licensed under [GPL-3.0-only](LICENSE). The [BaKoMa font license](data/bakoma/LICENSE_BAKOMA) is separate. See the [user guide](docs/GUIDE.md) for setup and limitations, [report an issue](docs/DEVELOPMENT.md#report-an-issue) or [contribute](CONTRIBUTING.md).
