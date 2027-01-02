# Iocaste development reference

[Iocaste](../README.md) · [Build requirements](INSTALL.md#build-from-source) · [Contributing](../CONTRIBUTING.md)

[Offline commands and tests](#development-and-tests) · [Document guarantees and limits](#document-guarantees-and-limits) · [Report an issue](#report-an-issue)

## Development and tests

See [Contributing](../CONTRIBUTING.md) for how to choose checks and propose a change, and [Packaging](../packaging/README.md) for the manual source and Arch release checklist.

The desktop and headless executables both handle `--version`, `new`, `inspect` and `edit` before GTK startup. These examples use the headless build:

```sh
make headless
build/iocaste-cli --version
build/iocaste-cli new build/example.ipynb
build/iocaste-cli inspect tests/fixtures/three-results.ipynb
build/iocaste-cli edit tests/fixtures/mixed.ipynb 1 'print(42)' build/edited.ipynb
build/iocaste-cli inspect build/edited.ipynb
make check         # documents, storage, drafts, output, tables, display IDs, mesh decoder and CLI
make sanitize      # ASan + UBSan for the same checks
make check-roundtrip  # compare edited notebooks, including saved outputs

# Offline desktop checks, with desktop dependencies installed
make check-gui     # version and GTK tests on a private Broadway display
make check-install # temporary custom prefix, installed math preview and uninstall
```

`edit INPUT INDEX TEXT NEW_FILE` replaces the source of one zero-based cell, not its saved results. `new` and `edit` refuse existing destinations. Use fresh paths when repeating the examples. `make clean` removes the entire `build/` directory, including example notebooks; keep personal work elsewhere.

**[Native tables](OUTPUTS.md#native-tables).** `make check` runs `test-table` (Data Resource and CSV), `test-table-html` (Gumbo fragment parsing, literal values, layout and rejection limits) and `test-table-actions` (exact ordering and delimited copy) without GTK, Cyllene or a kernel. The saved examples in `tests/fixtures/tables.ipynb` and `tests/fixtures/html.ipynb` need no execution. `make check-gui` adds `test-table-view` for focus, selection, sorting and clipboard behavior, `test-presentation` for saved producer examples, updates and snapshots, and `test-report` for static fallback and escaping.

**[Presentations](GUIDE.md#presenting-a-notebook).** `make check` exercises grouping, visibility, navigation and isolated preferences. `make check-gui` covers the [demo](slides.ipynb), playback, SVG resolution and layout, marker menus, cell history, drafts and Save As. `make check-wayland` also checks scroll rebound during a reveal, the GL viewport against displayed bounds at different zoom levels, keyboard and wheel focus on saved 3D plots, and fallback after GL loss. For a manual exchange, mark cells of all three types, save a copy and inspect both the roles and the actual audience sequence in another viewer. Saving the metadata alone does not establish playback compatibility.

**[Offline report export](OUTPUTS.md#export-a-report).** `make check` tests publication-sized output traversal and static alternatives without GTK. `make check-gui` covers the worker, PDF bytes, escaping, scope, cancellation, create-only storage and confirmed PDF replacement. For strict media coverage run `IOC_REPORT_REQUIRE_MEDIA=1 build/broadway build/test-report`. Chooser confirmation needs a compositor. For an independent content check export `docs/report.ipynb` without code, check all five rows and the plot, then use `qpdf --check`, `pdftotext` and `pdfimages -list` if available. These tools are not application dependencies.

`make check-gui` uses the C23 driver `build/broadway` and `gtk4-broadwayd` with a private Unix socket, memory settings and no session bus. No offline check needs Python. Each offline `test-gui` group (`/gui`, `/gui/save`, `/gui/recovery`) runs in its own process with the same deadline. GLib’s `-p` selector only includes direct children. For GUI sanitizers, use `ASAN_OPTIONS=detect_leaks=0 make BUILD=build/sanitize SANITIZE=address,undefined check-gui` (no leak checking of toolkit caches).

The offline Broadway driver removes inherited live flags and ignores alternate notebook suites unless their exact `-p` test path is requested. For example, `build/broadway build/test-gui -p /gui/markdown-math -p /gui/math-fallbacks` always selects offline math checks. The pointer and strict media checks remain available.

**Optional Linux drivers.** `make drivers` builds the tools without running them. Use the source root as your working directory and replace `build` with your `BUILD` directory where appropriate. The extra dependencies below are for testing only.

- `make check-recovery` tests crashes and recovery in Bubblewrap at five seconds. `build/w5-run --help` lists longer runs and interrupted saves.
- `make check-wayland` tests the GL renderer on a private compositor. This and the other compositor checks need headless Mutter, D-Bus, Xwayland, Xlib and Xau.
- `make check-desktop` runs keyboard, pointer, layout and reading-mode checks in Bubblewrap. It also needs AT-SPI, libdbus, XTest and Cairo. Find screenshots beside the workspace executable. For a subset, use `build/n8-desktop --help`; never run `n8-checks` directly.
- `make check-portal` uses XTest to cancel both chooser dialogs on a private display with `xdg-desktop-portal` and its GTK backend.
- `make build/benchmark` then `build/benchmark --probe simple` measures loading synthetic notebooks with Cairo-generated images. `wayland` and `ibus` also run offline. Only `python` and `replacements` start a Python kernel.

For a real GL display test, run `M3_NOTEBOOK=tests/fixtures/m3-formats.ipynb build/test-gui -p /m3/notebook` after `make build/test-gui`. This opens a temporary test window on the current display. When running the binary directly, unset `IOC_LIVE_KERNEL` for offline testing. The M3, M4 overlay and M4 notebook probes require both an explicit live kernel matching the notebook and `M3_LIVE=1`, `M4_LIVE=1` or `M6_EXECUTE=1`, respectively. Broadway sets `IOC_LIVE_KERNEL` only with `--live ID`.

**Optional live tests** start real kernels and execute code as your user. Choose a trusted, installed kernelspec and a disposable profile. The driver isolates the display and checks for leftover connection files in a temporary directory, but does not sandbox kernel code. Live kernels use local TCP sockets.

| Choose one check | Command |
|---|---|
| Python, including lifecycle, range and restart tests | `make check-live` (defaults to `python3`) |
| Julia or R, using your installed ID | `make check-live KERNEL=julia-1.13` or `make check-live KERNEL=ir` |
| Optional Lysithea development build only, with a Wolfram license and no other Wolfram kernel running | `make check-live KERNEL=lysithea` |
| Python live controls with ipywidgets 8 | `IOC_M7=1 make check-live KERNEL=python3` |
| Also exercise NumPy, Matplotlib and Seaborn | `IOC_M7=1 IOC_M10_SCIENCE=1 make check-live KERNEL=python3` |

To test a **trusted Lysithea source checkout**, `make build/m10-gtk` then `build/m10-gtk PATH --run` stages that project with its own Python `build.py` and checks widgets in isolation. This is a licensed test: close other Wolfram kernels first. It is separate from the installed-kernel checks.

**Optional live Python tables** are separate from `make check-live`. Use a trusted `python3` kernelspec with pandas and ipywidgets 8. The test uses a temporary home and Jupyter/IPython profile, clears `PYTHONPATH` and disables Python’s user site. The kernel and packages must be available there.

```sh
make build/test-table-live
build/broadway --live python3 build/test-table-live
```

`/tables/python-live` runs `tests/fixtures/tables-python.ipynb`, checks the three table views and follows the **Stops** slider through two replacements. It saves a temporary copy and reopens it offline to check that the widget snapshots did not change the serialized notebook or execution count.

## Document guarantees and limits

- Model API (`src/notebook.h`) and implementation (`src/notebook.c`): open nbformat 4 documents, create 4.5 notebooks, inspect kernel name, cells and counts, insert, move, delete, change source, track edits and save. Cell objects stay valid across moves and saves, not deletion. Existing optional IDs survive; new cells get UUIDs for 4.5 and later. Code, Markdown and raw sources are editable. Unknown cell types can be moved intact but not edited as text.
- The original bytes and an immutable JSON document form the saved baseline. Reverting a source or move can restore a clean document. A clean Save As preserves every byte. Edited saves copy untouched JSON verbatim, including key order, whitespace, escapes, numeric spelling, attachments and unsupported MIME data. Moving a cell preserves its contents. Changing only its execution count leaves its outputs untouched.
- Sources keep their string or array form. An edited array is split at line feeds, reusing existing separators and unchanged lines at the same positions where possible. New cells, added fields and changed output arrays use compact JSON. Insertions and deletions can change separators. This minimizes diffs; it does not guarantee a one-line diff for every edit.
- Only notebook envelope and selected cell fields are validated. This is **not** full schema validation. Duplicate root/cell keys, duplicate or malformed IDs, invalid source arrays, bad code output containers and invalid execution counts are rejected. Unknown nested data stays opaque. Read source lengths explicitly: JSON can encode embedded NULs.
- Edits to `metadata.slideshow.slide_type` preserve the cell object, other fields and source/result revision. Missing, `""` and `"-"` mean Continue; changing to Continue writes `""`. Undo keeps the original marker spelling, including an absent field. A split preserves the first ID and carries exclusions, saved visibility and raw target to the second half. A merge can absorb only compatible continuations or cells with the same exclusion, without losing unrelated metadata.
- `src/deck.c` maps a frozen notebook to slides, steps and cell indices before projection. `src/slides.c` prepares one column in batches, optionally staging a short successor. A column waits for its own mesh selections before collecting pending image and formula jobs, including newly selected fallbacks. It never borrows an editor camera or connects to a widget model. Unrevealed rows contribute to layout but are unmapped and excluded from input. One large slide can still require the entire notebook. `src/slide-settings.c` stores only zoom, heading depth and marker visibility in `$XDG_CONFIG_HOME/iocaste/presentation` (default `~/.config/iocaste/presentation`) on normal exit.
- Range execution snapshots eligible cells at submission. Repeat uses the last selected batch’s live card identities, not indices, notebook IDs or old code. A changed membership invalidates the batch. Restart-and-run rechecks the session and the requested endpoint before capturing any source.
- For cross-cell `update_display_data`, `src/displays.c` checks the live card, execution count and SHA-256 of the accepted compact output array. Nettle computes this local fingerprint without retaining a second copy of the outputs. A save can replace the underlying JSON and restore a different key order without changing the cell revision.
- `src/output.c` keeps each Jupyter `error` at its original output index even when adjacent streams share a preview block. Find keeps that index separate from the preview position and never infers one for combined streams. Error summaries share up to half the 32 KiB text budget, at most 1 KiB each. [View Error](OUTPUTS.md#inline-results) reads the committed record, not the truncated preview. The comparison with submitted code, skipped status and failure indicators stay local to the window.
- Reports take a read-only snapshot after chooser confirmation. The worker uses `ioc_output_report_blocks()` (1 MiB text per cell including notices, 2,048 blocks, 16,384 styling spans and bounded traversal). A skipped JSON value gets an explicit notice. Markdown rich layout accepts up to 1 MiB per input. Export does not reuse GTK previews or read live model state.
- PDF uses a private PangoCairo context in points and a bounded Cairo stream. It embeds sandboxed equations at a nominal 600 or 300 ppi with the same physical box. SVG is decoded to pixels at a target 300 ppi rather than importing potentially active PDF commands. Bitmaps retain source detail. Wide grids and oversized rows can fall back to labeled records. Missing fonts or unwrappable runs fail explicitly.
- Media admission closes after 30 seconds, 128 image or 128 formula attempts respectively, or 64 × 1,048,576 aggregate decoded pixels. Each image allows 16 MiB encoded input, 8,192 pixels per side and 8 × 1,048,576 pixels total. Individual sandbox operations have five-second deadlines. HTML allows 32 MiB of encoded PNGs. These are not a total time or RSS bound. Both formats use `ioc_write_bytes()` only after successful generation; a final sync or identity failure can leave publication uncertain. The default is create-only. After PDF chooser acceptance the worker records the destination's `lstat` identity. The chooser supplies only a path, so Iocaste asks separately before rendering a replacement. Only that confirmed, unchanged file is eligible for replacement; an initially absent destination still uses `RENAME_NOREPLACE`. For a named notebook the worker checks both the current source path and the device/inode captured from the opened or published file. Redirecting a symlink does not make the original notebook an eligible PDF target.
- [Table previews](OUTPUTS.md#native-tables) validate each representation separately. `src/table.c` accepts at most 64 members each in the output record and MIME bundle. Duplicate `data` or `output_type` keys rule out all grids; a repeated MIME key rules out that candidate. CSV requires UTF-8 without a leading byte order mark. The same routing checks apply to [HTML Preview](OUTPUTS.md#html-preview).
- `src/html.c` parses a `text/html` fragment in a `div` context with Gumbo. Reject parser errors, reordered text, unsupported attributes, elements and styles across the whole fragment. Allow implied table bodies and optional cell ends. Validate decoded UTF-8, row groups, spans and rectangular coverage. Preserve nonbreaking spaces and literal omissions. Neither class names nor captions, row labels or type annotations identify a producer or schema.
- Cap the input before parsing, including at most 1,024 `<` bytes. The accepted tree has at most 2,048 nodes, depth 24, 12 attributes per element, 1,024 attributes total and 8 KiB of style text. These are acceptance bounds, not a memory quota on the native parser. The DOM and its borrowed input are released together. `src/table-html.c` projects a standalone rectangular table onto the ordinary grid. Other supported documents use `src/html-view.c`: selectable GTK labels with local Pango attributes, not markup, and grids with actual cell extents. Output Options owns blocks only for its selected output. Neither path passes raw HTML to the report exporter.
- A Data Resource contains only `schema` and an array of row objects in `data`. Each entry in `schema.fields` needs a unique `name` (nonblank string or integer other than `-0`, matched as text) and a `type`: `integer`, `number`, `boolean`, `string`, `datetime` (text) or `any` (scalars only). The schema also accepts `missingValues: []` and a nonempty `primaryKey` array of distinct field names. Source positions identify rows, not key values.
- [Table Schema](https://specs.frictionlessdata.io/table-schema/) and field descriptors each allow up to 16 distinct keys, including the required ones. The preview ignores extra scalar annotations (text, numbers, booleans or null) without removing them from the notebook. Keys, string names and annotation strings are limited to 256 UTF-8 bytes each, numeric tokens to 128 bytes. They count toward the same 1 MiB budget as the data. Nested annotations and unsupported rules for conversion, validation or ordering (such as `format`, `decimalChar`, `constraints` or `categoriesOrdered`) disable that view.
- Storage (`src/storage.c`) pins the destination directory, stages a file there (anonymously where supported), syncs it, rechecks the directory identity, publishes by rename and syncs the directory. Save As uses `RENAME_NOREPLACE`. In-place saves coordinate cooperating writers, recheck identity and exact saved bytes, and reject symlinks, hard links, non-regular and read-only targets. A clean Save opens the notebook read-only and verifies it under a shared lock without rewriting it. A missing, changed or unverifiable file cannot rebase the document. If replacement is refused before the byte comparison, the worker separately verifies the original without retrying the write. Matching bytes on a read-only file are not an external edit.
- Clean verification and replacement retry a busy directory lock for about 500 ms. Timeout fails before publication. Save As doesn’t take this lock. This bounds only the lock wait, not filesystem I/O or the delay before the next recovery checkpoint.
- Replacement requires matching owner, group and ordinary mode bits. Iocaste refuses special mode bits, extended POSIX access ACLs on either file (including inherited ACLs) or an inconclusive ACL check. Other extended attributes are not preserved.
- Staged edits stay private through the first file sync. Under an exclusive directory lock, Iocaste compares the original bytes for notebook saves and verifies the current destination for all replacements before restoring permissions. A mode change requires another file sync. Only an unnamed `O_TMPFILE` may gain group or other permissions; Iocaste checks access before linking it and rechecks file identities before rename. The named fallback supports owner-only replacements. Failure before publication leaves the destination untouched by Iocaste.
- After rename and directory sync, Iocaste checks that the parent still names the pinned directory and the requested path still names the staged file. A failed sync or final check leaves the save marked uncertain and the window unsaved. These checks can detect displacement, not prevent it: a writer ignoring the lock can replace the file between the last check and rename. Iocaste keeps no backup of a displaced file.
- The model API is synchronous. The window (`src/window.c`) and draft scheduler (`src/recovery.c`) use independent snapshots in `GTask` workers. GTK keeps the live model, installs the saved baseline and retains later changes against it. A detected conflict or unverifiable original keeps the window eligible for drafts and prompts on close even if the model is clean. A failed discard keeps the draft lease for explicit retry unless the recorded publication is gone or displaced. Closing while leaving the draft requires a separate confirmation and an unchanged approved revision. A changed save temporarily needs space for the serialized document and a new parsed tree.
- Startup checks abandoned first-checkpoint reservations separately from published drafts. Reclamation requires an exclusive inactive lease, an otherwise empty directory, a verified complete stage for that lease and a fresh identity check under the root lock. The locks coordinate Iocaste writers; they cannot prevent name changes by an outside process ignoring them. A stage is never reopened as a recovery copy.
- The editor (`src/editor.c`) builds the first cell immediately after parsing. Subsequent low-priority GLib callbacks add up to eight cells or about 4 ms of work per batch, whichever comes first. This permits early editing without waiting on a compositor frame clock. **Select All Cells** uses the same interruptible build as a distant jump and applies the selection only when the last editor is ready. This is incremental construction, not virtualization: all editors are eventually resident. A single very large cell may exceed the batch budget.

## Report an issue

[Search existing issues or open a new one on GitHub](https://github.com/coxackie/iocaste/issues). Include:

- The version from **F10 → About Iocaste** or `iocaste --version`, Linux distribution, desktop and display backend, and whether you built from source or installed a package. For a build failure, include the command and first error, plus `pkg-config --modversion cyllene gtk4 libadwaita-1 yyjson gumbo nettle` and `pkg-config --variable=public_api cyllene`.
- Steps to reproduce, expected and actual behavior, and whether it happens offline, after reopening or only with a live kernel. For live problems include the kernelspec ID and kernel version.
- A minimal, sanitized example or a reference to a bundled fixture. For rendering issues, include the affected output type and a screenshot if safe.

Review source, metadata, outputs, tracebacks and paths before sharing. Never attach secrets, connection files, recovery drafts, license data or private notebooks.
