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
make check         # documents, storage, drafts, output, display IDs, mesh decoder and CLI
make sanitize      # ASan + UBSan for the same checks
python3 tests/roundtrip.py build/iocaste-cli  # compare edited notebooks, including saved outputs

# Offline desktop checks, with desktop dependencies installed
make check-gui     # version and GTK tests on a private Broadway display
python3 tests/install.py  # temporary custom prefix, installed math preview and uninstall
```

`edit INPUT INDEX TEXT NEW_FILE` replaces the source of one zero-based cell, not its saved results. `new` and `edit` refuse existing destinations. Use fresh paths when repeating the examples. `make clean` removes the entire `build/` directory, including example notebooks; keep personal work elsewhere.

`make check-gui` uses Python’s standard library and `gtk4-broadwayd` for test isolation only. The test driver (`tests/broadway.py`) uses a private Unix socket for Broadway, memory settings and no session bus. For GUI sanitizers, use `ASAN_OPTIONS=detect_leaks=0 make BUILD=build/sanitize SANITIZE=address,undefined check-gui` (no leak checking of toolkit caches).

The offline Broadway driver removes inherited live flags and ignores alternate notebook suites unless their exact `-p` test path is requested. For example, `python3 tests/broadway.py build/test-gui -p /gui/markdown-math -p /gui/math-fallbacks` always selects offline math checks. The pointer and strict media checks remain available.

For a real GL display test, run `M3_NOTEBOOK=tests/fixtures/m3-formats.ipynb build/test-gui -p /m3/notebook` after `make build/test-gui`. This opens a temporary test window on the current display. When running the binary directly, unset `IOC_LIVE_KERNEL` for offline testing. The M3, M4 overlay and M4 notebook probes require both an explicit live kernel matching the notebook and `M3_LIVE=1`, `M4_LIVE=1` or `M6_EXECUTE=1`, respectively. Broadway sets `IOC_LIVE_KERNEL` only with `--live ID`.

**Optional live tests** start real kernels and execute code as your user. Choose a trusted, installed kernelspec and a disposable profile. The driver isolates the display and checks for leftover connection files in a temporary directory, but does not sandbox kernel code. Live kernels use local TCP sockets.

| Choose one check | Command |
|---|---|
| Python, including lifecycle, range and restart tests | `make check-live` (defaults to `python3`) |
| Julia or R, using your installed ID | `make check-live KERNEL=julia-1.13` or `make check-live KERNEL=ir` |
| Optional Lysithea development build only, with a Wolfram license and no other Wolfram kernel running | `make check-live KERNEL=lysithea` |
| Python live controls with ipywidgets 8 | `IOC_M7=1 make check-live KERNEL=python3` |
| Also exercise NumPy, Matplotlib and Seaborn | `IOC_M7=1 IOC_M10_SCIENCE=1 make check-live KERNEL=python3` |

## Document guarantees and limits

- Model API (`src/notebook.h`) and implementation (`src/notebook.c`): open nbformat 4 documents, create 4.5 notebooks, inspect kernel name, cells and counts, insert, move, delete, change source, track edits and save. Cell objects stay valid across moves and saves, not deletion. Existing optional IDs survive; new cells get UUIDs for 4.5 and later. Code, Markdown and raw sources are editable. Unknown cell types can be moved intact but not edited as text.
- The original bytes and an immutable JSON document form the saved baseline. Reverting a source or move can restore a clean document. A clean Save As preserves every byte. Edited saves copy untouched JSON verbatim, including key order, whitespace, escapes, numeric spelling, attachments and unsupported MIME data. Moving a cell preserves its contents. Changing only its execution count leaves its outputs untouched.
- Sources keep their string or array form. An edited array is split at line feeds, reusing existing separators and unchanged lines at the same positions where possible. New cells, added fields and changed output arrays use compact JSON. Insertions and deletions can change separators. This minimizes diffs; it does not guarantee a one-line diff for every edit.
- Only notebook envelope and selected cell fields are validated. This is **not** full schema validation. Duplicate root/cell keys, duplicate or malformed IDs, invalid source arrays, bad code output containers and invalid execution counts are rejected. Unknown nested data stays opaque. Read source lengths explicitly: JSON can encode embedded NULs.
- Storage (`src/storage.c`) pins the destination directory, stages a file there (anonymously where supported), syncs it, rechecks the directory identity, publishes by rename and syncs the directory. Save As uses `RENAME_NOREPLACE`. In-place saves coordinate cooperating writers, recheck identity and exact saved bytes, and reject symlinks, hard links, non-regular and read-only targets. A clean Save opens the notebook read-only and verifies it under a shared lock without rewriting it. A missing or changed file fails verification and cannot rebase the document.
- Replacement requires matching owner, group and ordinary mode bits. Iocaste refuses special mode bits, extended POSIX access ACLs on either file (including inherited ACLs) or an inconclusive ACL check. Other extended attributes are not preserved.
- Staged edits stay private through the first file sync. Under an exclusive directory lock, Iocaste compares the original bytes once and verifies the current destination before restoring permissions. A mode change requires another file sync. Only an unnamed `O_TMPFILE` may gain group or other permissions; Iocaste checks access before linking it and rechecks file identities before rename. The named fallback supports owner-only replacements. Unrelated writers can still race a final check. Failure before publication leaves the old path and edits intact. If the rename succeeds but directory sync fails, Iocaste tracks the published destination, reports uncertain durability and keeps the notebook marked unsaved. Save again.
- The model API is synchronous. The window (`src/window.c`) and draft scheduler (`src/recovery.c`) use independent snapshots in `GTask` workers. GTK keeps the live model, installs the saved baseline and retains later changes against it. A changed save temporarily needs space for the serialized document and a new parsed tree.
- The editor (`src/editor.c`) builds the first cell immediately after parsing. Subsequent low-priority GLib callbacks add up to eight cells or about 4 ms of work per batch, whichever comes first. This permits early editing without waiting on a compositor frame clock. It is incremental construction, not virtualization: all editors are eventually resident. A single very large cell may exceed the batch budget.

## Report an issue

[Search existing issues or open a new one on GitHub](https://github.com/coxackie/iocaste/issues). Include:

- The version from **F10 → About Iocaste** or `iocaste --version`, Linux distribution, desktop and display backend, and whether you built from source or installed a package. For a build failure, include the command and first error, plus `pkg-config --modversion cyllene gtk4 libadwaita-1 yyjson` and `pkg-config --variable=public_api cyllene`.
- Steps to reproduce, expected and actual behavior, and whether it happens offline, after reopening or only with a live kernel. For live problems include the kernelspec ID and kernel version.
- A minimal, sanitized example or a reference to a bundled fixture. For rendering issues, include the affected output type and a screenshot if safe.

Review source, metadata, outputs, tracebacks and paths before sharing. Never attach secrets, connection files, recovery drafts, license data or private notebooks.
