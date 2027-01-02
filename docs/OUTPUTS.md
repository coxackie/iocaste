# Markdown, math and results in Iocaste

[Iocaste](../README.md) · [User guide](GUIDE.md) · [Running code](GUIDE.md#running-code)

- [Markdown](#markdown-preview) · [Mathematics](#mathematics) · [Inline results](#inline-results) · [Export a report](#export-a-report)
- [Tables](#native-tables) · [HTML Preview](#html-preview) · [3D previews](#interactive-3d-previews) · [Animations](#playing-animations) · [Live controls](#live-controls)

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

**Variables and names.** `gt^2` and `g t^2` both mean *g* times *t* squared. Use `\sin x` for a function, `\operatorname{rank}(A)` for a named operator and `\mathrm{kg}` for an upright unit.

**Wide equations.** Display equations follow the notebook zoom. If an equation is wider than its cell, scroll sideways over it with a touchpad, **Shift+scroll** or the horizontal scrollbar. Scrolling vertically still moves the notebook.

**Copying a formula.** Right-click a rendered result, or focus it and press **Menu** or **Shift+F10**. **Copy LaTeX** (also **Ctrl+C** with the picture focused) copies the supplied `text/latex`, including delimiters and whitespace. **Copy Plain Text** is present only for a valid `text/plain` alternative up to 64 KiB. It copies that exact value, which might be a multiline expression, an object description or text containing terminal escapes, not necessarily executable code. Markdown displays offer LaTeX only; select inline math as part of the surrounding text. Copying never runs code or edits the notebook.

The renderer (`src/render-tex.c`) uses a subset of Lasem’s itex, not a TeX compiler. Use ASCII notation inside formulas, e.g. `\theta` rather than `θ`, `\frac{1}{2}` and `\sqrt{x}`. Macros, external files, packages, links and arbitrary markup are not supported. A formula that cannot be rendered stays literal or falls back to the kernel’s plain text. Limits include 4 KiB per expression and 128 formulas per Markdown cell.

Each formula runs in its own Bubblewrap sandbox. Editing a preview or closing the notebook discards obsolete results and lets active helpers finish in the background. A stalled helper is stopped after five seconds. The four [BaKoMa Computer Modern fonts](../data/bakoma/LICENSE_BAKOMA) are private to the renderer; no system font installation is needed. Keep `build/iocaste-render/` beside the development executable.

**Additional notation.** Try `\dfrac{a}{b}`, `\operatorname{rank}(A)`, `\widehat{x}`, `\limsup`, `\liminf`, `\substack`, `cases`, `split`, or a rectangular `\begin{array}{lr}…\end{array}` with up to 16 `l`, `c` or `r` columns. Use two braced arguments for `\dfrac`. Keep `\text{…}` to simple ASCII labels (up to 128 characters) and `\operatorname{…}` to letters, digits and spaces (up to 32). No nested commands in either, optional row gaps or custom column specifications. For example, use `A^{\dagger}` for an adjoint, `A \otimes B` for a tensor product and `A \triangle B` for a symmetric difference. Standalone symbols include `\infty`, `\hbar` and `\aleph`.

For bounds above and below an integral, use `\int\limits_{0}^{1} x\,dx`. Only this exact `\int\limits_{…}^{…}` form with two braced bounds supports `\limits`. Use `\int_{0}^{1}` for side scripts. Other supported operators include `\coth`, `\bmod`, `\setminus` and the logic symbols `\neg`, `\wedge`, `\vee`, `\veebar` and `\Leftrightarrow`.

Open `tests/fixtures/m9-producers.ipynb` offline to compare saved results from Python, Julia and R. It combines different languages; do not run the whole notebook in one kernel.

## Inline results

**Cell … of … → Show or Hide Outputs** folds the current cell's result area, including a live stream, without clearing it. Use **Show Outputs** or Find to reveal it. Reading Mode restores the previous folds on exit.

**Cell … of … → Output Options…** works on one cell with completed results in either mode. Choose an output number and, when available, a representation. **Show Inline** changes just that preview; **Automatic** restores normal selection. Choices are not saved. Interactive slots can restrict switching. The separate reader handles up to 1 MiB of text per record (64 JSON levels).

**Find in output** (`Ctrl+F` in the reader) searches the current text representation, including text beyond the inline preview. It ignores case and matches literal text. Use Enter or F3 for the next match and Shift+Enter or Shift+F3 for the previous one. Switching records or formats resets the search. **Open in Reader** from notebook Find starts at the first hit in the first matching readable format, not necessarily the same occurrence or inline format. Unavailable text is distinct from a search with no matches.

**Copy Text** and **Save As…** use the readable text without terminal styling, JSON, or literal Markdown, CSV or TeX source as text. PNG/APNG, JPEG and GIF can be saved as original image bytes. No raw HTML or SVG export. Choose a new local filename; existing files are never replaced.

**View Error** below a cell’s results opens **Output Options** at that error, even offline. Wait until the cell is no longer running or queued. Try cell 2 in `tests/fixtures/mixed.ipynb`: the button opens output 5 (`ValueError: invalid`), not the earlier `stderr` warning. A saved error doesn’t set [Last Failed Cell](GUIDE.md#running-code), which follows runs in this session.

### Export a report

Open [Free fall, frame by frame](report.ipynb) and choose **F10 → Export Report…**. Try **PDF → Without code** for an illustrated explanation. Choose **Export…** and a local `.pdf` filename. To update an existing PDF, check the path and size in Iocaste’s **Replace Existing File?** dialog and choose **Replace**. This check applies even if the file chooser also asked you to confirm. The example already contains the measurements, plot and table. No kernel, browser or TeX installation is needed.

- **Format:** PDF adds page numbers and bookmarks for Markdown headings. Choose A4 or Letter, portrait or landscape and 10–35 mm margins (default 20 mm). HTML produces a self-contained `.html` page that adapts to the reader’s window.
- **Content:** **With code** includes inputs. **Without code** keeps Markdown, raw cells and committed outputs. **Results only** omits all cell inputs, including Markdown and raw cells. Cell and execution numbers keep their original values.
- **Scope:** export the whole notebook, exactly the selected cells in notebook order or the current heading section, including its subsections. Only available scopes appear. Folds and hidden outputs do not exclude content.
- **Report Details:** enter an optional title and author. A blank title uses the notebook filename, not its folder. No author is inferred.

Accepting the file chooser captures unsaved edits and committed results, not work still running. You can continue editing or close the window. **Cancel** stops generation, not a write already in progress. PDF replacement refuses links, read-only files, the notebook itself and destinations that change during generation. If the notebook has moved or its original path can’t be checked, choose a new report filename. HTML reports always need a new filename. Export does not run code, connect to widgets or change the notebook.

PDF keeps ordinary text, code and table values searchable. Equations and figures are images, not selectable text. PDF prefers sandbox-rendered SVG for print detail; HTML prefers a saved bitmap and embeds only freshly encoded PNGs. Neither includes raw SVG, executable HTML, scripts or network resources. Markdown links retain the label, not the destination.

Animations show the first decoded frame. Widgets and Plotly figures use committed alternatives, not live values or your camera position. For a different 3D view, [export it separately as PNG](#interactive-3d-previews). Unsupported content can appear as literal text or an omission notice.

Reports prefer the usual image, math and text alternatives, including plain text and literal CSV. Otherwise a supported [Data Resource](#native-tables) can supply a static table with escaped headings and values, marked nulls, the supplied row count and a warning. It uses source order, not your sort or selection. If earlier output exhausts the text budget, Iocaste does not substitute a table for a skipped text alternative. Reports never import the producer’s HTML or convert CSV to a grid.

Reports allow 1 MiB of output text per cell, independently of the 32 KiB editor preview. Check for truncation notices. A report over 64 MiB or 2,000 PDF pages fails rather than writing a partial document. Try a smaller selection, or HTML if a PDF font is unavailable.

**Omitting code is not redaction.** Outputs can include tracebacks, echoed code or sensitive values. Review before sharing and keep the `.ipynb` as the original.

### Slide PDFs

[Export Slides as PDF](GUIDE.md#exporting-slides-as-pdf) follows the audience view, not the report’s content and scope settings. Text and code remain searchable. Equations and SVG use the same sandboxed print rendering as reports. A complete small Data Resource or CSV grid can appear in place of the text alternative. Animation uses the first decoded frame. Widgets use committed alternatives, never live state.

For a 3D plot, a usable saved image takes priority. Otherwise Iocaste tries to render a still from supported saved Plotly geometry at the initial camera, not a view you rotated during the talk. If rendering isn’t available, look for the missing-figure notice and the producer’s fallback. No kernel or network access is needed.

The same 64 MiB, 2,000-page and media limits apply. A slide that doesn’t fit stops export rather than shrinking text, clipping the slide or adding pages. As with a PDF report, replacement requires confirmation and generation must succeed before writing.

### Preview formats and limits

The result view (`src/results.c`) uses the same ordered blocks for provisional, completed and reopened results. Each `display_data` or `execute_result` gets one slot, not one widget per representation. Stream updates do not restart unchanged image decodes. When a live plot is replaced, the previous graphic stays visible until the new image, mesh or fallback is ready. Moving a cell moves its output. Clearing, replacing or closing a slot cancels pending image work.

- After a supported [live control](#live-controls) or [3D preview](#interactive-3d-previews), the image loader (`src/image.c`) tries **SVG → PNG → APNG → GIF → JPEG → `text/latex` → text fallback** for live and saved results, regardless of MIME key order. PNG includes animated PNG sent as `image/png`. An invalid representation does not hide another or prevent the next result. It handles wrapped base64 strings and string arrays, checks actual format and dimensions, scales down proportionally and respects per-MIME width/height hints. Unsupported bundles list MIME names. HTML and JavaScript never execute.
- Text fallbacks include indented `application/json`, literal `text/markdown`, `text/plain`, literal `text/csv` and finally the original TeX. Markdown paired with HTML or TeX prefers a usable plain alternative so table syntax does not hide values. A JSON string stays a quoted string. Output Markdown is not a Markdown cell. Where available, **Copy Plain Text** copies the unformatted plain alternative.
- Image decoding runs asynchronously in Glycin's Bubblewrap sandbox. Missing loaders, disabled sandbox support, corrupt payloads or exhausted budgets produce fallbacks, not an unsandboxed retry. Image limits: 10 seconds per Glycin attempt, 16 MiB encoded per candidate, 8192 pixels per side and 16,777,216 pixels per image. Images and math share two concurrent jobs, up to 1,024 waiting jobs, 128 MiB for queued/active input buffers and 256 MiB for retained texture pixels. These are not total memory limits: original JSON, decoded notebook state, widgets and decoder processes cost additional memory.
- For image-heavy notebooks, Iocaste can release distant saved still PNG textures after 3.5 seconds of idle time or immediately under pixel pressure. It keeps the layout and re-decodes eligible images on approach. A distant jump can briefly show reserved space. It keeps at most 128 such PNGs, charged at most 1 MiB each. Large encoded files can still fall back. This does not alter the notebook.
- SVG results and Markdown attachments use the page zoom and display scale. Iocaste keeps the old picture visible while it requests a sharper one. SVG sources share a 16 MiB cache with the saved PNGs. If a source doesn't fit or a refresh fails, the existing picture stays in place.
- For a Jupyter `error` record, the preview reserves space for a short exception name and message even after a long stream. It adds the summary if the traceback doesn’t already include it. Ordinary `stderr` stays stream text. Block and traversal limits can still hide a later error; choose its output number directly in **Output Options**.
- Live previews coalesce events at 50 ms intervals. Text distinguishes stderr and substitutes visible NULs. Carriage returns replace progress lines, including across consecutive chunks of the same stream. Basic ANSI bold and foreground colors adapt to the theme; other terminal commands are not executed. These presentation changes do not rewrite the saved stream. Long text blocks (over 4 KiB) use a selectable read-only scrolling view. Lines can wrap mid-word so even long, unbroken streams remain practical to display. Per-cell display limits (32 KiB text, 256 blocks plus a truncation notice, bounded traversal) do not truncate stored outputs. The document keeps the whole bundle, including nested JSON, metadata and unrendered formats.

### Native tables

Open `tests/fixtures/tables.ipynb` offline to explore saved Python, R and Julia results. Choose **Cell … of … → Output Options…**, then the output number and representation. This works in Reading Mode too.

In **Automatic**, look for **View Table** below the usual text or in place of an unsupported output notice. Plots, images, formulas and live controls keep their inline priority. **View Table** on a completed result opens **Output Options** at that output, with the first available view in this order:

- **Table** (`application/vnd.dataresource+json`) uses the schema’s field order, including any index column. Each row must supply each field exactly once. Values can be strings, numbers, booleans or JSON nulls. Numbers keep their original spelling. Short annotations such as a column description stay in **Data Resource JSON**. If the schema requests an unsupported conversion, the table view is unavailable rather than guessing at values.
- **CSV Table** (`text/csv`) gives columns numbered headings. **The first row is data**, even if it looks like a header. All fields are text. Use comma-separated rows of equal width with LF or CRLF endings. Double quotes can enclose commas and line breaks; double a quote inside a quoted field.
- **Table Preview (HTML)** (`text/html`) accepts a single rectangular table from any kernel, with up to two heading rows and optional row labels, caption and footer. It preserves duplicate headings, spaces, literal pipes and omission marks. All values are text, even if they look like numbers. There is no sort. For merged cells or mixed results, look for [HTML Preview](#html-preview) instead.

For example, run `import polars as pl` and then `pl.DataFrame({"item": ["α", "β"], "n": [1, 2]})` in a Python kernel with Polars. Choose **View Table**. The default Polars 2.2.0 preview keeps the shape, column names, types and displayed quotes. A row of `…` can stand for omitted rows. If the producer omits columns or uses an unsupported layout, use the plain text instead.

In Julia, try `using DataFrames; frame = DataFrame(item=["α", "β"], n=[12, missing])`. **View Table** keeps the row numbers and displayed type labels. The explicit `pretty_table(HTML, frame)` output can also supply a grid. Labels such as `Int64?` are display text, not a schema. Plain text boxes from `PrettyTable(frame)` stay text. For a larger table, publish `text/csv` explicitly.

**How much did the kernel send?** Table and CSV Table count the rows supplied and warn **Data may be partial or rounded**. In **Where the views disagree**, choose **Table** and sort `n` descending. The largest of the 60 supplied values is `59`, though pandas shows `64` and reports 65 rows in HTML. In **Precision**, compare `0.0` in Table with `1.250000e-12` in Plain Text. **Producer preview · May omit or format values** means the HTML view shows what the producer chose to display. Iocaste never fetches missing rows or combines representations.

**Sizing.** Small tables and live snapshots open in compact dialogs. Wider or taller tables scroll. Initial column widths use the headings and up to 32 sampled rows. Drag column boundaries to resize; scrolling and sorting keep your widths.

**Inspect and sort.** Click a cell or use the arrow keys to read its full value below the grid. The grid shortens values after 128 characters and headings after 64. Hover over the detail label below the grid for the full heading. **Ctrl+click** toggles rows and **Shift+click** selects a range. Click a sortable heading or choose **Sort → Ascending / Descending** and a column. Ties keep source order and selected rows stay selected. **Sort → Reset Sort** restores the supplied order.

Only columns with one non-null value type can sort. Numbers compare as exact decimals, `false` precedes `true` and text uses UTF-8 byte order, including dates and CSV (`10` before `2`). Nulls come last ascending and first descending. Mixed, all-null and numeric columns with exponents outside the signed 32-bit range cannot sort.

- **Copy Value** copies the full focused value, regardless of row selection. **Empty string** copies as empty text. A JSON **Null** disables the button and leaves the clipboard unchanged.
- Select one or more rows and choose **Copy Rows**. Set **First column** and **Last column** (inclusive, starting at 1, initially all columns), then **Copy TSV** or **Copy CSV**. Rows follow display order, separated by LF, with no added headings. A final newline is added only to preserve a last row consisting of a single null. Nulls give unquoted empty fields and empty strings give `""`. Fields containing the separator, quotes or line breaks are quoted, with internal quotes doubled. If the result exceeds 1 MiB, select less; nothing is copied.
- With the grid focused, **Ctrl+C** copies the value with zero or one row selected, or the selected rows as TSV using the current column range. **Check untrusted values before pasting into a spreadsheet.** A spreadsheet may interpret text such as `=1+2` as a formula.

These read-only views neither call the kernel nor edit the notebook. Switching representations or closing the dialog discards the sort and selection. The grid has no **Show Inline** or **Save As…**. To copy or save the supplied representation rather than selected rows, switch to **Data Resource JSON** (indented `.json`) or **CSV Source** (`.txt`) in **Output Options**. The separate text reader limits apply.

**Preview limits.** Table and CSV Table each allow 2,048 rows, 32 columns, 16,384 cells and 16 KiB per text field. The 1 MiB budget covers JSON keys, strings and number tokens or the joined CSV text (up to 4,096 parts). HTML allows 32 KiB in up to 1,024 parts, 64 rows, 16 columns and 256 cells including headings, with 1 KiB per decoded field. An invalid or oversized representation loses that view, not the saved data or other alternatives. Iocaste does not infer tables from aligned text, Markdown or ordinary JSON.

**Live results.** Inside a [live Output widget](#live-controls), **View Table** opens a **Table Snapshot** of that result, not the cell’s **Output Options**. An open snapshot stays fixed. Close it and choose **View Table** again to see a replacement. Run `tests/fixtures/tables-python.ipynb` in order with a trusted Python kernel, pandas and ipywidgets 8. Move **Stops** from **2** to **4**, then **1**. Check the last `total` each time: **14 → 41 → 2**. Save and report export use the cell’s original output, not the widget’s later tables. Reopening the notebook does not restore the live snapshot.

### HTML Preview

Select a cell with a completed result, open **Cell … of … → Output Options…** and choose **HTML Preview**. Try the field note and morning report in `tests/fixtures/html.ipynb`, or the grouped `width` heading in `tests/fixtures/tables.ipynb`. No kernel is needed.

This read-only view combines headings, paragraphs, emphasis, simple lists, preformatted code and tables. Merged headings span their columns; they are not duplicated as values. You can select and copy text, but formatting such as superscripts doesn’t transfer to plain text. For a standalone rectangular table, use **View Table** instead.

A paragraph containing just `$$…$$` or `\[…\]` can show a [display formula](#mathematics). Code, table contents and dollar signs in prose stay literal. For a standalone mathematical result, prefer `text/latex`.

Iocaste reads a subset of HTML, not a web page. It does not run scripts, fetch resources, follow links or reproduce CSS layouts. Unsupported content such as a form, embedded image, link, hidden element, unrecognized style, nested or ragged table can rule out the entire preview. Other representations and the original saved HTML stay intact. This does not change Markdown cells, automatic inline selection or report export.

The [HTML table limits](#native-tables) apply here too, counting every position covered by a span across all tables. Up to 128 text blocks (8 KiB each) and 16 display formulas (4 KiB each) fit within the same 32 KiB input limit.

### Interactive 3D previews

Scrolling over a plot normally scrolls the notebook. To zoom, hold **Ctrl** while scrolling, or **click** the plot first and then scroll. **Drag** to orbit or **Shift+drag** to pan. Dragging also enables wheel zoom. A hand cursor shows when scrolling will zoom. Release **Ctrl** for normal scrolling; if you clicked or dragged the plot, press **Escape**, move the pointer off the plot or move focus elsewhere.

Drag the rounded horizontal handle centered below the plot to change the height. It highlights on hover; the draggable area extends beyond the visible bar. **Reset** restores the producer's initial camera, fit and position. Saved plots work without a running kernel; camera and size changes are not saved.

With the plot focused, **arrows** orbit, **Shift+arrows** pan, **+ / −** zoom and **Home** resets the view. **Page Up / Down** shrink or grow the plot in the notebook. In [presentations](GUIDE.md#presenting-a-notebook) they change steps instead. Resizing and PNG export are available only in the notebook.

**Right-click the plot → Export as PNG…** (keyboard: focus the plot, then **Shift+F10** or the Menu key). Choose a local `.png` file. Iocaste captures the current view, including the background, visible lines and markers, axes and labels, but not the controls. Resize the plot or zoom the notebook above 100% to increase the export resolution. The GL view and PNG are limited to 8,192 pixels per side and 16,777,216 pixels total, including the GTK scale factor. This is a separate image: it neither edits the notebook nor calls the kernel. Older saved images remain in the MIME bundle for automatic fallback.

Iocaste reads `application/vnd.plotly.v1+json` from any kernel. The same rules apply to live and [saved figures](GUIDE.md#more-examples), regardless of which library produced them. Viewing needs no JavaScript, network access or Plotly installation.

**One scene, one camera.** Combine up to 16 opaque solids and 32 `scatter3d` traces, or use scatter alone. All traces rotate together. Solids hide lines and markers behind them. Lists and common little-endian Plotly typed arrays work.

- **`mesh3d`:** supply explicit zero-based triangle indices (`i`, `j`, `k`). Use a single `color`, one `facecolor` per triangle, one `vertexcolor` per vertex or numeric `intensity` per vertex. Face and vertex colors can be strings or RGB rows (integer channels 0–255, optional alpha 1).
- **`surface`:** supply a rectangular grid of finite heights with increasing numeric `x` and `y` axes, or omit the axes to use indices. Color by height or supply a matching `surfacecolor` grid.
- **`scatter3d`:** set `mode` to `lines`, `markers` or `lines+markers`. A `null` coordinate (NaN in a typed array) breaks the path and skips the marker. Per-sample style arrays still need an entry at each gap.

**Lines and markers.** Use straight, solid lines with one color and width per trace. Set a positive marker diameter per trace or sample, up to 64 logical pixels. Lines and marker outlines can be up to 32 logical pixels wide. Markers are flat discs at their centers’ depth, not spheres. Zooming leaves their diameters unchanged.

**Colors.** Use CSS color names, `#RRGGBB`, `rgb(r,g,b)` or `rgba(r,g,b,1)`. Marker fills and outlines accept a single color, per-sample colors or numeric arrays. For numeric data, use the default palette or specify `colorscale` as 2–256 ordered `[position, color]` stops from 0 to 1. Set `cmin` and `cmax` together or omit both. Only one marker trace may use an explicit `layout.coloraxis` scale instead.

Within a triangle, numeric color fields interpolate the normalized value before looking up its color. Explicit vertex colors interpolate RGB instead. As in Plotly, a surface palette with identical first and last colors uses vertex RGB interpolation too; sample such a field densely enough to capture intermediate colors.

For the Python examples below, select Plotly’s MIME renderer once per session:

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

Use `layout.scene` to set `bgcolor`, axis visibility, linear ranges enclosing the data, grid lines, ticks, titles, proportions and the initial camera. The background follows the figure, not the desktop theme. Labels stay upright; crowded tick labels may be omitted. For example:

```python
fig = go.Figure(go.Surface(z=[[0, 1, 0], [1, 2, 1], [0, 1, 0]]))
fig.update_layout(scene=dict(
    bgcolor='#f0f5ff', aspectmode='manual', aspectratio=dict(x=1, y=1, z=0.6),
    xaxis=dict(title='Distance', showgrid=True), zaxis=dict(title='Height'),
    camera=dict(eye=dict(x=1, y=-2, z=1.4), projection=dict(type='perspective'))))
```

Set `layout.meta.sceneBox` to `true` or `false` to control the bounding box separately from the axes. This optional hint is not a standard Plotly drawing option.

Use `None` in Python to separate paths. Try orbiting underneath the saved surface in `tests/fixtures/line-overlays.ipynb` to see the blue line.

```python
fig = go.Figure(go.Surface(x=[-1,1], y=[-1,1], z=[[0,0],[0,0]]))
fig.add_scatter3d(mode='lines', x=[-1,-.2,None,.2,1], y=[0,0,None,0,0],
                  z=[0,0,None,0,0], line=dict(color='#e63946', width=4))
```

**Preview limits.** Lighting, default palettes, tick placement and camera distance can differ from Plotly. The preview omits legends, color bars and hover text. It does not support multiple scenes, transparency, hidden traces, holes in surfaces, dashed lines, noncircular markers or animation. Unsupported settings inherited from `layout.template` also rule out the **whole figure**. For example, setting marker size does not override an inherited square symbol. Set `marker.symbol` to `circle` explicitly or remove that default.

**Per figure:** 16 MiB of Plotly JSON, 131,072 solid vertices (both before and after expanding face colors), 262,144 triangles and 65,536 scatter samples across all traces, including gaps. The marker budget is 16,777,216 square logical pixels. Each marker costs `ceil(diameter + 2 × outline width)²`, even at repeated coordinates. Gaps cost no marker area.

Only the preview needs OpenGL 3.3 or GLES 3.0. Up to 16 previews can be open across all windows. If GL is unavailable, a limit is reached or a trace is unsupported, Iocaste falls back to an image, text or a placeholder for the whole figure. The full bundle is preserved.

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

The manager (`src/widgets.c`) supports integer and floating sliders, ranges and number fields, single-line Text, Dropdown, RadioButtons, SelectionSlider, checkboxes, buttons, horizontal/vertical boxes and Output (replacement records or captured output). It does not load custom modules, binary widget state, web layouts, Play clocks or frontend links (`jslink`, `jsdlink`). Kernel-side links between supported controls still work. Unsupported panels use the original MIME alternatives. Opening a file never connects a saved widget ID to a live kernel. **Save preserves the execution’s original bundle, not later slider positions or plots.** On shutdown or restart, the initial plot or text returns. Run the cell again for fresh controls.

**Before sharing a notebook:** Iocaste preserves widget metadata saved by other clients but does not restore or refresh it. After a rerun, that metadata may still contain earlier values and outputs, while the new widget IDs have no matching saved state. Review the metadata before sharing. For a portable result, include a static plot or table in the cell output.
