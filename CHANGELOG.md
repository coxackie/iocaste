# Changelog

## Unreleased

- Open [Cell Actions](docs/GUIDE.md#editing-cells) by right-clicking either margin beside a cell, its number or unselected Markdown preview text. Source editors and selected text keep their native menus without an extra submenu.
- [Present a notebook](docs/GUIDE.md#presenting-a-notebook) offline with **F5** or start at the active cell with **Shift+F5**. Follow Jupyter slides, subslides and incremental reveals, or use Markdown headings. Slides wait for images and equations, keep a consistent zoom and restore your place when stepping back.
- Search for `presentation` or `slideshow` to start presenting. During a show, **Ctrl+?** lists the shortcuts and **F6** switches between the slide and toolbar. Controls wrap on narrow displays.
- Show a caption instead of a blank space while a saved PNG waits for image memory. Restore the picture in place when memory becomes available.
- [Export widescreen slide PDFs](docs/GUIDE.md#exporting-slides-as-pdf) with one page per reveal or one completed slide per handout page. Omit notes and hidden content, and identify slides that need splitting.
- Rotate and zoom supported saved 3D plots in slides without changing the notebook view. **Page Up / Down** still navigate, and **Escape** returns focus to the slide.
- Render 3D plots and SVG images at higher resolution when zooming in on notebooks and slides.
- [Mark cells](docs/GUIDE.md#marking-cells) from the cell menu or optional gutter buttons. Undo role changes, keep notes and skipped cells excluded on split, and refuse merges that would lose boundaries or change what the audience sees.

## 0.2.0 — Beta (2026-12-31)
### Editing and navigation

- Add a range to a [cell selection](docs/GUIDE.md#editing-cells) with **Ctrl+G**, the last cell number and **Alt+T**. **Ctrl+Enter** keeps the selection while running or previewing the active cell. **Ctrl+Shift+Enter** runs the selected code cells.
- Speed up deleting, cutting and restoring many nonadjacent cells.
- Find commands by phrases such as `add cell` and `change cell type`. See how many cells Duplicate and Delete affect before using them.
- Search the outline by parent heading as well as title. Keep your place when folding unrelated sections.
- Keep the cell selection and kernel readable in narrow windows by moving both menus to a second row when needed.
- Require an explicit command choice before clearing results, toggling recovery drafts or executing code from Search Commands. Show which cells the clear actions affect.
- Preserve your place and selection when closing Find without navigating. Continue from the same match after using the output reader. Back and Reading Mode now account for scrolling and tall cells.

### Mathematics and results

- Keep [wide equations](docs/OUTPUTS.md#mathematics) readable when zooming. Use **Shift+scroll** to scroll an equation sideways without moving the notebook.
- Align inline formulas with surrounding text in Markdown tables and exported HTML reports.
- Render `\dagger`, `\otimes`, `\hbar`, `\aleph` and `\triangle` in Markdown and kernel output.
- Render adjacent variables in math italics. In `gt^2`, only `t` is squared, just as in `g t^2`.
- Refresh automatic output previews when an earlier result changes how much text fits. Keep explicitly selected formats on unchanged outputs.
- Preserve unexpected output fields on Markdown and raw cells without treating them as code results during editing.

### Upgrading

[Upgrading from 0.1.1](docs/INSTALL.md#upgrading-from-an-older-build) requires no new dependencies, notebook conversion or kernel re-registration. The minimum public Cyllene version remains 0.1.0 with `public_api=0.1`.

## 0.1.1 — Beta (2026-12-30)

### Notebook view and navigation

- [Zoom the notebook](docs/GUIDE.md#notebook-view) from the header bar, with **Ctrl++** or **Ctrl+−**, or with **Ctrl+scroll** in the side margins. Click the percentage or press **Ctrl+0** to reset. Turn on **Show Cell Numbers** to see and select cells by position, independently of execution counts.
- Keep notebook cells available to screen readers at every zoom level.
- Search commands with **Ctrl+Shift+P**. Use **Ctrl+G** to add or remove cells from a selection by number. Run a selection again after editing it, or restart and run through the active cell.
- Select a named section in the outline to see its runnable count, fold it or run it without jumping there first.
- Limit Find and Replace to code or Markdown, search only saved output previews and search longer text in the output reader. The reader now scrolls to the selected result, even far below the inline preview.
- The purple notebook icon now shows Jupiter and its moon Iocaste. The symbolic version shows the moon and its orbit.

### Results and reports

- Rotate up to 16 opaque meshes and surfaces together in a [3D preview](docs/OUTPUTS.md#interactive-3d-previews). View lines and circular markers on their own or with solids, and compare face, vertex and surface colors offline.
- Scroll past 3D plots without zooming. Zoom with **Ctrl+scroll** or scroll after clicking or dragging a plot. A hand cursor shows when zoom is active.
- Preview [definite integrals with stacked bounds](docs/OUTPUTS.md#mathematics), logical conditions, set differences, modulo and hyperbolic cotangents in formulas from SymPy or any other kernel.
- Inspect [native tables](docs/OUTPUTS.md#native-tables) offline. Sort supplied Data Resource and CSV rows, preview rectangular HTML tables from any kernel, and copy a value or selected rows (TSV or CSV).
- Read formatted results, equations and merged table headings in [HTML Preview](docs/OUTPUTS.md#html-preview), without a browser or JavaScript.
- Open a table snapshot from a live widget without changing saved results. Tables and snapshots fit their contents, with resizable columns and scrolling for larger results.
- Data Resource tables accept short schema and field annotations from any producer. Reports can use a static Data Resource table as a fallback.
- [Export PDF or HTML](docs/OUTPUTS.md#export-a-report) for a whole notebook, selected cells or the current section, with code, without code or as results only. PDF adds paper settings, page numbers, heading bookmarks and searchable text. Confirm **Replace** in Iocaste to update only the inspected PDF. No kernel or browser required.
- Export up to 1 MiB of output text per cell independently of the shorter editor preview. Label static alternatives for animations, widgets and Plotly figures.
- Wrap long output by character to avoid stalls on streams without word breaks. Speed up updates to earlier cells with large outputs.

### Editing and execution

- Use Jupyter language hints for syntax highlighting when the kernel’s registered language has no matching grammar.
- Keep selected cells visible across heading edits and the caret in view while typing. Changing cell types preserves edits and text history in cells already of the requested type.
- Flag edited code even when a run returned only a count. See failures in folded sections, jump to the failed cell and distinguish skipped cells from fresh results.
- Show short error summaries after long streams. Open the exact error in [Output Options](docs/OUTPUTS.md#inline-results), including in saved notebooks.
- Closing an active kernel input prompt requests an interrupt and stops all queued cells in that window.

### Saving and recovery

- Limit the wait for a busy folder lock during Save. If the original has changed, disappeared or cannot be verified, keep recovery protection and offer **Save As** on close even after Undo.
- If draft removal fails on close, offer to retry, keep the notebook open or explicitly leave the draft for recovery.
- Protect the opened notebook from PDF replacement even if a link to it is redirected.
- Warn when recovery drafts are missing or stale after a failed checkpoint. Check unfinished writes at startup and release verified abandoned first-write reservations.

### Upgrading and testing

- [Upgrading from 0.1.0](docs/INSTALL.md#upgrading-from-an-older-build) requires no notebook conversion. Desktop builds and offline output tests now need Gumbo ≥ 0.14.1 and Nettle ≥ 3.10. The desktop also needs Cairo with PDF support. The minimum public Cyllene version remains 0.1.0.
- Run the [offline test suites](docs/DEVELOPMENT.md#development-and-tests) with native C23 drivers, without Python or its desktop testing packages.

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
