# Markdown, math and results in Iocaste

[Iocaste](../README.md) · [User guide](GUIDE.md) · [Running code](GUIDE.md#running-code)

- [Markdown](#markdown-preview) · [Mathematics](#mathematics) · [Inline results](#inline-results) · [Export an HTML report](#export-an-html-report)
- [3D previews](#interactive-3d-previews) · [Animations](#playing-animations) · [Live controls](#live-controls)

Try [Damped oscillations](oscillations.ipynb) offline to see Markdown, a displayed equation and a saved plot together. Other examples under `tests/fixtures/` are in the source tree.

## Markdown preview

Saved Markdown cells open in preview; new ones start in the editor. Select a Markdown cell and use **Edit** or **Preview** in the top toolbar to switch. **Ctrl+Enter** previews locally, even without a selected kernel. **Shift+Enter** also advances, adding a code cell at the end. The editor retains its buffer, cursor and undo history. Only edits or structural changes affect the document; a preview is never saved as an output.

The renderer (`src/markdown.c`) uses md4c callbacks and selectable GTK/Pango text, not an HTML renderer. It supports headings, emphasis, strikethrough, inline and block code, quotes, rules, nested lists, task markers and aligned tables. Task markers are read-only. HTML is shown as text. Only HTTP(S) links with a host and no credentials are active.

Put `![description](attachment:name)` in its own paragraph to show a PNG, APNG, GIF, SVG or JPEG from that cell’s attachments. The same sandbox and budgets as [inline results](#inline-results) apply. Other images show alternative text; preview never reads an image from a URL or local path. Editing releases displayed images and cancels pending loads.

Preview limits per cell include 1 MiB of source, 1,024 renderer widgets, 32 levels of block or inline nesting, 128 KiB of markup per label, 1,024 active links and 32 standalone attachment lookups. Excess images use alt text. On a parser or size-limit failure, a literal preview shows up to 16 KiB; **Edit** still exposes the complete source. These limits do not cap document or editor memory.

## Mathematics

**Markdown cells.** Preview works offline without a kernel or a TeX installation. Use `$x_i^2$` inline and `$$…$$` for a centered display. You can put the delimiters on separate lines directly between lines of prose; no blank lines are required. Keep display math outside emphasis, links and tables. For example:

```markdown
A quarter turn maps $(x, y)$ to $(x', y')$ using the matrix
$$
\boxed{R = \begin{pmatrix}0 & -1 \\ 1 & 0\end{pmatrix}}.
$$
In coordinates:

$$
\begin{aligned}
x' &= -y \\
y' &= x
\end{aligned}
$$
```

Use `\boxed{…}` to frame an expression (see the sampling times example (`tests/fixtures/display-math.ipynb`)), `&` to separate matrix columns or mark where equations align, and `\\` to start another row. Use `aligned` inside `$$…$$`, not `align*`, which starts its own display. [Jupyter Notebook](https://jupyter-notebook.readthedocs.io/en/stable/examples/Notebook/Typesetting%20Equations.html) also recognizes standalone environments; Iocaste treats them as ordinary Markdown. Use code spans or fences to show literal TeX. Inline math wraps with the text and copies as TeX. The preview may fold line breaks to spaces; **Edit** shows the original source.

**Code cells.** Printing a string does not typeset it. A kernel can return `text/latex` for a mathematical result. For example, in Python with IPython:

```python
from IPython.display import Math, display
display(Math(r"\int_{-\infty}^{\infty} e^{-x^2}\,dx = \sqrt{\pi}"))
```

Live and saved `text/latex` results accept bare math or an expression enclosed in `$…$`, `$$…$$`, `\(…\)` or `\[…\]`. See the math notebook (`tests/fixtures/math.ipynb`). The notebook keeps the original MIME bundle, not a screenshot of the formula. The same rules apply to every kernel. A matrix printed as plain text stays text; a mathematical `pmatrix` can render. LaTeX documents, prose with embedded formulas, lists and `tabular` are not math displays.

**Copying a formula.** Right-click a rendered result, or focus it and press **Menu** or **Shift+F10**. **Copy LaTeX** (also **Ctrl+C** with the picture focused) copies the supplied `text/latex`, including delimiters and whitespace. **Copy Plain Text** is present only for a valid `text/plain` alternative up to 64 KiB. It copies that exact value, which might be a multiline expression, an object description or text containing terminal escapes, not necessarily executable code. Markdown displays offer LaTeX only; select inline math as part of the surrounding text. Copying never runs code or edits the notebook.

The renderer (`src/render-tex.c`) uses a subset of Lasem’s itex, not a TeX compiler. Use ASCII notation inside formulas, e.g. `\theta` rather than `θ`, `\frac{1}{2}` and `\sqrt{x}`. Macros, external files, packages, links and arbitrary markup are not supported. A formula that cannot be rendered stays literal or falls back to the kernel’s plain text. Limits include 4 KiB per expression and 128 formulas per Markdown cell.

Each formula runs in its own Bubblewrap sandbox. Editing a preview or closing the notebook discards obsolete results and lets active helpers finish in the background. A stalled helper is stopped after five seconds. The four [BaKoMa Computer Modern fonts](../data/bakoma/LICENSE_BAKOMA) are private to the renderer; no system font installation is needed. Keep `build/iocaste-render/` beside the development executable.

**Additional notation.** Try `\dfrac{a}{b}`, `\operatorname{rank}(A)`, `\widehat{x}`, `\limsup`, `\liminf`, `\substack`, `cases`, `split`, or a rectangular `\begin{array}{lr}…\end{array}` with up to 16 `l`, `c` or `r` columns. Use two braced arguments for `\dfrac`. Keep `\text{…}` to simple ASCII labels (up to 128 characters) and `\operatorname{…}` to letters, digits and spaces (up to 32). No nested commands in either, optional row gaps or custom column specifications. Standalone symbols such as `\infty` now render too.

Open `tests/fixtures/m9-producers.ipynb` offline to compare saved results from Python, Julia and R. It combines different languages; do not run the whole notebook in one kernel.

## Inline results

**Cell … of … → Show or Hide Outputs** folds the current cell's result area, including a live stream, without clearing it. Use **Show Outputs** or Find to reveal it. Reading Mode restores the previous folds on exit.

**Cell … of … → Output Options…** works on one cell with completed results in either mode. Choose an output number and, when available, a representation. **Show Inline** changes just that preview; **Automatic** restores normal selection. Choices are not saved. Interactive slots can restrict switching. The separate reader handles up to 1 MiB of text per record (64 JSON levels). **Copy Text** and **Save As…** use the readable text without terminal styling, JSON, or literal Markdown, CSV or TeX source as text. PNG/APNG, JPEG and GIF can be saved as original image bytes. No raw HTML or SVG export. Choose a new local filename; existing files are never replaced.

### Export an HTML report

**F10 → Export HTML Report → With Code… / Without Code…** writes a standalone local `.html` file from a snapshot, including unsaved edits and committed outputs, without starting a kernel. Reports include Markdown, math, plots and text. Use browser print for paper or PDF.

For plots and Markdown attachments, Iocaste prefers a usable raster image. If none is available, it renders SVG in the image sandbox. Reports embed only fresh PNGs, never raw SVG. Animations become stills. Unsupported, oversized or interactive content uses a static fallback. Reports are capped at 64 MiB and contain no scripts or network resources.

**Without Code hides code inputs, not raw cells, output, tracebacks or code echoed by a kernel.** Folds are not redaction. Review before sharing; keep the `.ipynb` as the original.

### Preview formats and limits

The result view (`src/results.c`) uses the same ordered blocks for provisional, completed and reopened results. Each `display_data` or `execute_result` gets one slot, not one widget per representation. Stream updates do not restart unchanged image decodes. When a live plot is replaced, the previous graphic stays visible until the new image, mesh or fallback is ready. Moving a cell moves its output. Clearing, replacing or closing a slot cancels pending image work.

- After a supported [live control](#live-controls) or [3D preview](#interactive-3d-previews), the image loader (`src/image.c`) tries **SVG → PNG → APNG → GIF → JPEG → `text/latex` → text fallback** for live and saved results, regardless of MIME key order. PNG includes animated PNG sent as `image/png`. An invalid representation does not hide another or prevent the next result. It handles wrapped base64 strings and string arrays, checks actual format and dimensions, scales down proportionally and respects per-MIME width/height hints. Unsupported bundles list MIME names. HTML and JavaScript never execute.
- Text fallbacks include indented `application/json`, literal `text/markdown`, `text/plain`, literal `text/csv` and finally the original TeX. Markdown paired with HTML or TeX prefers a usable plain alternative so table syntax does not hide values. A JSON string stays a quoted string. Output Markdown is not a Markdown cell. Where available, **Copy Plain Text** copies the unformatted plain alternative.
- Image decoding runs asynchronously in Glycin's Bubblewrap sandbox. Missing loaders, disabled sandbox support, corrupt payloads or exhausted budgets produce fallbacks, not an unsandboxed retry. Image limits: 10 seconds per Glycin attempt, 16 MiB encoded per candidate, 8192 pixels per side and 16,777,216 pixels per image. Images and math share two concurrent jobs, up to 1,024 waiting jobs, 128 MiB for queued/active input buffers and 256 MiB for retained texture pixels. These are not total memory limits: original JSON, decoded notebook state, widgets and decoder processes cost additional memory.
- For image-heavy notebooks, Iocaste can release distant saved still PNG textures after 3.5 seconds of idle time or immediately under pixel pressure. It keeps the layout and re-decodes eligible images on approach. A distant jump can briefly show reserved space. The cache is bounded (128 images, 1 MiB charged per image at most, 16 MiB total); large encoded files and other formats can still fall back. This does not alter the notebook.
- Live previews coalesce events at 50 ms intervals. Text distinguishes stderr and substitutes visible NULs. Carriage returns replace progress lines, including across consecutive chunks of the same stream. Basic ANSI bold and foreground colors adapt to the theme; other terminal commands are not executed. These presentation changes do not rewrite the saved stream. Long text blocks (over 4 KiB) use a selectable read-only scrolling view instead of rewrapping a full label on every update. Per-cell display limits (32 KiB text, 256 blocks plus a truncation notice, bounded traversal) do not truncate stored outputs. The document keeps the whole bundle, including nested JSON, metadata and unrendered formats.

### Interactive 3D previews

**Drag** to orbit, **Shift+drag** to pan and **scroll** over the plot to zoom. Drag the rounded horizontal handle centered below the plot to change the height. It highlights on hover; the draggable area extends beyond the visible bar. **Reset** restores the producer's initial camera, fit and position. Saved plots work without a running kernel; camera and size changes are not saved.

With the plot focused, **arrows** orbit, **Shift+arrows** pan, **+ / −** zoom, **Page Up / Down** shrink or grow the plot and **Home** resets the view.

**Right-click the plot → Export as PNG…** (keyboard: focus the plot, then **Shift+F10** or the Menu key). Choose a local `.png` file. Iocaste captures the current view, including the background, visible lines, axes and labels, but not the controls. Resize the plot first to change the export resolution. The limit is 8,192 pixels per side and 16,777,216 pixels total at the GTK scale factor. This is a separate image: it neither edits the notebook nor calls the kernel. Older saved images remain in the MIME bundle for automatic fallback.

Any kernel can supply `application/vnd.plotly.v1+json`. For the Python examples below, select Plotly’s MIME renderer once per session:

```python
import plotly.graph_objects as go
import plotly.io as pio

pio.renderers.default = "plotly_mimetype"
go.Figure(go.Mesh3d(x=[0,2,0,0], y=[0,0,1,0], z=[0,0,0,3],
                    i=[0,0,0,1], j=[2,1,3,2], k=[1,3,2,3]))
```

In Julia with Plots.jl, select the Plotly backend instead of GR:

```julia
using Plots
plotly()
xs = -2:0.1:2; ys = -1.5:0.1:1.5
surface(xs, ys, [sin(x*y) for y in ys, x in xs])
```

Use one opaque `mesh3d` with explicit zero-based triangle indices, or a rectangular `surface` with finite heights and increasing numeric axes. Lists and common little-endian Plotly typed arrays work. The viewer needs no JavaScript, external resources or Plotly installation.

**The whole frame rotates.** Use `layout.scene` to set `bgcolor`, axis visibility, linear ranges enclosing the data, grid lines, ticks, titles, proportions and the initial camera. The background follows the figure, not the desktop theme. Labels stay upright; crowded tick labels may be omitted. **Reset** returns to the supplied viewing direction. For example:

```python
fig = go.Figure(go.Surface(z=[[0, 1, 0], [1, 2, 1], [0, 1, 0]]))
fig.update_layout(scene=dict(
    bgcolor='#f0f5ff', aspectmode='manual', aspectratio=dict(x=1, y=1, z=0.6),
    xaxis=dict(title='Distance', showgrid=True), zaxis=dict(title='Height'),
    camera=dict(eye=dict(x=1, y=-2, z=1.4), projection=dict(type='perspective'))))
```

Set `layout.meta.sceneBox` to `true` or `false` to control the bounding box separately from the axes. This optional hint is not a standard Plotly drawing option. Lighting, tick placement and camera distance are approximations, not a reproduction of every chart style. Older outputs without scene details use defaults. Re-run a trusted cell with a producer that exports those settings to recover its intended presentation.

Add **3D line overlays** with `scatter3d` traces in `mode: "lines"` in the same scene. Use `null` to separate paths (`None` in Python), a solid opaque line color and a width up to 32 logical pixels. The lines rotate with the solid; parts behind it are hidden. Try the saved example (`tests/fixtures/line-overlays.ipynb`) without running a kernel. Orbit underneath to see the blue line.

```python
fig = go.Figure(go.Surface(x=[-1,1], y=[-1,1], z=[[0,0],[0,0]]))
fig.add_scatter3d(mode='lines', x=[-1,-.2,None,.2,1], y=[0,0,None,0,0],
                  z=[0,0,None,0,0], line=dict(color='#e63946', width=4))
```

OpenGL 3.3 or GLES 3.0 is needed for the preview only. Unsupported figures (including multiple solids, markers, dashed lines, holes and animation), unavailable GL and exhausted budgets use the usual image or text fallback for the **whole figure**. If the kernel sent only Plotly JSON or HTML, a placeholder may be all that is available. The full bundle is preserved. Per-figure ceilings: 16 MiB, 131,072 solid vertices, 262,144 triangles, 32 line traces and 65,536 line samples combined, including gaps.

### Playing animations

Open the traveling wave (`tests/fixtures/animation.ipynb`) and press **Play** below the plot. GIF and animated PNG start paused. **Pause** holds the current frame. Drag the slider or focus it and use the arrow keys to step through frames; seeking pauses playback. Playback stops on the last frame, and **Play** starts it again. You can do this offline. The frame position is not saved and playback does not mark the notebook as changed.

The kernel must publish the **encoded image** as `image/gif`, `image/png` or `image/apng`, not an HTML player, widget or filename. If a bundle includes a valid SVG, that takes priority. For example, in Python with a Matplotlib animation `ani` and Pillow installed, use a fresh filename:

```python
from IPython.display import Image, display
ani.save('wave.png', writer='pillow', fps=5)
display(Image(filename='wave.png'))  # or use .gif for both filenames
```

The slider selects precomputed frames; it does not call the kernel. Each animation may contain up to 100 frames and 64 MiB of decoded pixels within the shared image budget. Export smaller frames or fewer of them if needed. Use 8-bit PNG or GIF: 16-bit animated PNG and APNG combining `PREVIOUS` disposal with `OVER` blending fall through to the next representation due to decoder limitations. The original data stays in the notebook.

## Live controls

Run a trusted cell that publishes **Jupyter Widgets v2**. Unlike [Play](#playing-animations), changing a live control can run a callback in the current kernel. It does not rerun the cell or advance its execution count. No browser, JavaScript or Jupyter Server is involved.

For Python, use a kernel with `ipywidgets` 8 (optional Arch package `python-ipywidgets`):

```python
import ipywidgets as w

def square(n):
    print(n * n)

w.interactive(square, n=w.IntSlider(value=2, min=0, max=10, continuous_update=False))
```

Release the slider when it reads **7**. The output below it should print **49**. The mouse wheel and arrow keys move a slider by one configured step, including fractional steps. Page Up and Page Down make larger changes. For continuous updates, the thumb follows your drag while Iocaste paces requests using recent callback times. It combines unsent values for each control and sends the final value; you need not wait for every intermediate plot. Button clicks stay ordered. Release-only controls do not send the intermediate values. Commit a numeric field with Enter. During a cell run, controls pause. Use **Interrupt** for a slow callback, or **Restart** to discard the session.

To update a label, equation and plot together, assign all three records to `out.outputs` in **one** operation. Iocaste keeps the previous set visible until every replacement is ready or has a fallback. Separate writes and output captured by `with out:` can still appear incrementally. Try **Setup** and **One change, three records** in the Python widget lab (`tests/fixtures/m10a-python.ipynb`): release **n** at **5** and look for `n = 5`, `5² = 25` and a 5 × 5 grid of dots.

**In the same notebook**, try **Cube** and `Δ` in Automatic controls. In Indices and intervals, choose **Linear** and **Fine**, then set **Low** to 3 and **High** to 7 for `N = 5`. These are two handles for one interval; the kernel receives a single ordered pair. For the NumPy/Matplotlib example, choose **Median**, 1.5 to 6.5, and turn **Scale** off: the result is 16. The two live Play examples intentionally fall back to text; GIF/APNG playback is separate.

Dropdowns and radio buttons send option indices, not labels. **No selection** (or Delete) requests a cleared choice; a kernel can restore a required selection. If a kernel is replacing options, the control can briefly be disabled. Move selection sliders with the arrow keys. Single-line text fields update as you type unless the producer requests a commit: then press Enter or leave the field. Enter also sends an explicit submit event, not a button click. In `interact_manual`, committing a changed text field can itself trigger the Python function.

When a live 3D result changes in the same slot, your adjusted rotation, zoom, pan and plot height carry over. **Reset** returns to the current figure’s starting camera; it changes neither the height nor the controls. To keep the current view, export a PNG before closing the session.

The Julia example (`tests/fixtures/m7-julia.ipynb`) publishes the same standard models directly with IJulia. IRkernel 1.3.2 (`tests/fixtures/m7-r.ipynb`) supports comms but does not put the widget protocol version in the expected envelope; its example is static.

The manager (`src/widgets.c`) supports integer and floating sliders, ranges and number fields, single-line Text, Dropdown, RadioButtons, SelectionSlider, checkboxes, buttons, horizontal/vertical boxes and Output (replacement records or captured output). It does not load custom modules, binary widget state, web layouts, Play clocks or frontend links (`jslink`, `jsdlink`). Kernel-side links between supported controls still work. Unsupported panels use the original MIME alternatives. Opening a file never connects a saved widget ID to a live kernel. **Save preserves the execution’s original bundle, not later slider positions or plots.** Existing notebook widget metadata is preserved, not restored. On shutdown or restart, the initial plot or text returns. Run the cell again for fresh controls.
