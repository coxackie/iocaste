# Iocaste user guide

[Iocaste](../README.md) · [Installation](INSTALL.md) · [Markdown, math and results](OUTPUTS.md) · [Development](DEVELOPMENT.md)

- **Read and edit:** [Shortcuts](#keyboard-shortcuts) · [Reading Mode](#reading-without-editing) · [Present](#presenting-a-notebook) · [Find and navigate](#finding-and-navigating) · [Edit cells](#editing-cells) · [Save and recover](#saving-and-recovery)
- **Run code:** [Choose a kernel](#running-code) · [Code assistance](#code-assistance) · [Live controls](OUTPUTS.md#live-controls) · [Export a report](OUTPUTS.md#export-a-report)

## Quick start

Open a local `.ipynb` with **Ctrl+O** or pass a filename to `iocaste`. If you’re replacing an older build, [close it first](INSTALL.md#upgrading-from-an-older-build).

Try [Damped oscillations](oscillations.ipynb). The equation and both curves are saved, so you can view them without Python. Press **Ctrl+Shift+R** to read without the code, then press it again to edit. Use **Ctrl+Shift+S** to save a copy under a new name. To try the suggested change, select a trusted Python kernel with NumPy and Matplotlib, edit the value and press **Ctrl+Enter** in the code cell.

**Keep backups.** This beta supports local nbformat 4 notebooks, not remote servers or collaborative editing. Only [run code](#running-code) from notebooks and kernelspecs you trust. Code and callbacks from [live controls](OUTPUTS.md#live-controls) run with your permissions. Renderer isolation does not sandbox the kernel.

## More examples

These examples use the uninstalled desktop and notebooks in the source tree:

```sh
build/iocaste                              # untitled notebook
build/iocaste docs/report.ipynb           # F10 → Export Report… for a plot, equations and a table
build/iocaste docs/slides.ipynb           # F5 for a five-slide sonar lesson
build/iocaste tests/fixtures/wave-6.ipynb # navigation, outputs, reports and optional Python exercises
build/iocaste tests/fixtures/markdown.ipynb  # native preview with an embedded SVG
build/iocaste tests/fixtures/math.ipynb    # inline, display and saved math
build/iocaste tests/fixtures/mixed.ipynb   # open an existing file
build/iocaste tests/fixtures/three-results.ipynb  # three saved PNGs, no kernel required
build/iocaste tests/fixtures/animation.ipynb  # saved traveling wave, press Play
build/iocaste tests/fixtures/m3-formats.ipynb  # four interactive 3D previews and three PNG controls
build/iocaste tests/fixtures/scene-layout.ipynb  # same surface with and without axes and grids
build/iocaste tests/fixtures/geometry-julia.ipynb
build/iocaste tests/fixtures/geometry-python.ipynb
```

**Offline 3D check.** Open the geometry notebooks one at a time without running any cells. Each has eight saved [3D previews](OUTPUTS.md#interactive-3d-previews).

- **Julia:** In example 7, drag to look under the saddle. Hidden parts of the red line come into view. Two gold dots mark the crossings.
- **Python:** Rotate both octahedra together (2). Compare the stars colored by face (3) and by vertex (4). Hold **Ctrl** over the sphere (5). When the hand appears, scroll to zoom in: the dots spread apart but keep their sizes. Release **Ctrl** to scroll the notebook again. Choose **Reset** to restore the view.

Use **Save As** to experiment without modifying a fixture. Open accepts multiple local paths from the command line. Each notebook has its own window. Open can reuse a clean, offline untitled window; if a paste arrives during Open, the edited window is kept. Closing a modified notebook prompts to save, discard or cancel. Save As creates a new file and refuses to overwrite an existing one.

## Keyboard shortcuts

| Action | Shortcut |
|---|---|
| Search and run commands | Ctrl+Shift+P or F10 → Search Commands |
| Search keyboard shortcuts | Ctrl+? or F10 → Keyboard Shortcuts |
| New / Open / Save / Save As / Close | Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+Shift+S / Ctrl+W |
| Enter / exit Reading Mode | Ctrl+Shift+R |
| Present from the start / current cell | F5 / Shift+F5 |
| Zoom notebook in / out / reset | Ctrl++ (or Ctrl+=) / Ctrl+− / Ctrl+0 |
| Find / Replace in notebook | Ctrl+F / Ctrl+H |
| Next / previous match while search is open | F3 / Shift+F3 |
| Search the notebook outline | Ctrl+Shift+O |
| Go to cell number / Back | Ctrl+G / Alt+Left |
| Add or remove a cell by number | Ctrl+G → enter number → Alt+A (add) or Alt+R (remove) |
| Add a range to the selection | Ctrl+G → enter the other end → Alt+T, or Ctrl+Shift+click |
| Open the cell context menu | Ctrl+F10 or right-click either margin beside a cell |
| Insert code / Markdown / raw below selection | Ctrl+Alt+C / M / R |
| Focus previous / next visible cell | Alt+Up / Down |
| Extend or shrink a single range | Alt+Shift+Up / Down, or Shift+click another cell’s editor, prompt or Markdown preview |
| Toggle a cell / return to one cell | Ctrl+click / Escape |
| Move a contiguous selection one position | Ctrl+Alt+Up / Down |
| Copy / cut / paste whole cells below / duplicate | Ctrl+Shift+C / X / V / D |
| Undo / redo a cell operation | Ctrl+Alt+Z / Ctrl+Alt+Shift+Z |
| Run or preview the active cell / also advance / also insert code below | Ctrl+Enter / Shift+Enter / Alt+Enter |
| Run selected code cells | Ctrl+Shift+Enter |
| Edit a Markdown preview | Enter or double-click |
| Switch between notebook and toolbar / open main menu | F6 / F10 |

The stripe marks selected cells. The input prompt **[5]** means execution 5 in the kernel session, not cell 5 in the file. **↳** marks the output area; hover over it for the number of output records. The count is also included in the cell’s accessible description. The title shows a dot while changes are unsaved.

## Notebook view

**Zoom** with **−** and **+** beside the outline in the header bar, or press **Ctrl+−** and **Ctrl++**. You can also hold **Ctrl** and scroll in either side margin outside the cells. Click the percentage or press **Ctrl+0** to return to 100%. Zoom ranges from 50% to 200% and works in Reading Mode. Text reflows, and the toolbars stay the same size. Use **Shift+scroll** to read a [wide equation](OUTPUTS.md#mathematics) without moving the rest of the page sideways. Over a [3D plot](OUTPUTS.md#interactive-3d-previews), **Ctrl+scroll** zooms the plot instead.

**Show Cell Numbers** in the main menu puts each cell’s position in the margin, matching **Ctrl+G**. Click a number to select its cell, or Shift+click to extend a selection. Folded cells still count. Reading Mode hides the numbers until you return to editing. **Code Line Numbers** numbers the lines inside each code cell separately.

These settings apply to the current window only. They don’t change the saved notebook or its HTML and PDF reports.

## Reading without editing

Choose **Reading Mode** from the main menu or press **Ctrl+Shift+R**. Markdown renders as prose. Code with visible results folds to **Show Source**; source-only cells stay readable. Open the cell-position menu to **Show or Hide Cell Source**, including Markdown. Find can reveal a matching source read-only. Navigate, select and copy as usual. The floating toolbar and inline Run buttons disappear, spacing tightens and **Ctrl+F10** offers only reading actions. Use **Exit Reading Mode** or repeat the shortcut to return to editing at your current place. The previous Markdown edit/preview choices and hidden rows return; section folds remain as you left them.

Reading Mode belongs to one window. It does not start a kernel, change notebook metadata or erase undo history. It disables source edits, replacement, structural changes, clearing, new executions, kernel selection, assistance and live widget input. Local playback, 3D camera controls and export still work. **It is not a sandbox or a frozen snapshot:** already submitted work can finish and change results. Interrupt and Shut Down remain available for a running kernel. Save still writes the notebook, including any changes made before entering the mode.

**Keyboard:** Alt+Up/Down moves by visible cell. From an editor, Ctrl+Tab moves on without indenting. F6 moves between the notebook and toolbar. After dismissing a header or toolbar popover, press Escape or F6 to return to the selected cell. Use Tab to reach selectable output, playback and plot controls, and Shift+F10 or Menu for available context menus.

## Presenting a notebook

Open [How tall is the wreck?](slides.ipynb) and press **F5**. Advance through five fullscreen slides, revealing the equations one step at a time. **Shift+F5** starts at the active cell’s step. For notes or skipped cells, that’s the preceding step, or the first if none precedes it. **Escape** returns to the notebook.

| Action | Keys |
|---|---|
| Advance / go back one step | Right / Left, Page Down / Page Up, Space / Shift+Space |
| Next / previous main slide | Ctrl+Right / Ctrl+Left |
| Down / up the current stack of subslides | Ctrl+Down / Ctrl+Up |
| Scroll within a tall slide | Down / Up or the wheel |
| First / last step | Home / End |
| Blank to black / white | B / W; press again or click to resume |
| Focus slide content / switch between slide and toolbar | Tab / F6 |
| Return from a control to navigation / end the show from navigation | Escape |
| Show presentation shortcuts | Ctrl+? |

You can also start from **Ctrl+Shift+P**: search for `presentation` or `slideshow`. During the show, focused controls keep their own arrow and Space keys. Press **Escape** to return to slide navigation.

Slides reserve space for later reveals. A new step scrolls into view if needed; going back restores your earlier position. The arrows at the bottom work even when another control has keyboard focus. **Auto** uses one zoom for the whole presentation based on window width. Use **Ctrl++** and **Ctrl+−** to adjust it (50–400%) or **Ctrl+0** to return to Auto. Notebook zoom is independent.

In either view, zooming in redraws interactive 3D plots and SVG images at higher resolution within [preview limits](OUTPUTS.md#inline-results). It cannot add samples to a surface or recover detail missing from a saved PNG or GIF.

**Explore a saved 3D plot.** Try `tests/fixtures/scene-layout.ipynb` with **F5**. Click, drag or **Tab** to a plot. An outline and a toolbar hint show when it has focus. Drag or use the arrows to rotate, hold **Shift** to pan, press **+ / −** to zoom and **Home** to reset. Scrolling moves the slide unless you hold **Ctrl** over the plot or click it first. **Page Up / Down** still change steps. **Escape** returns from slide content to navigation; press it again to end the show.

The [3D view](OUTPUTS.md#interactive-3d-previews) and [animation controls](OUTPUTS.md#playing-animations) are independent of the notebook. They need no kernel. If the plot is unsupported, OpenGL is unavailable or the preview budget is full, the slide uses a saved alternative or a notice.

**With markers**, F5 uses the notebook’s slides, subslides and fragments and shows code with its results. **Without those markers**, it groups cells by Markdown headings and shows results without code. Try [Free fall, frame by frame](report.ipynb): the default **H1–2** starts a slide at each level 1 or 2 heading. Choose **H1** for fewer breaks. **F10 → Presentation → Present by Headings** also works on a marked notebook, without changing its markers.

**Show Code** applies only to this presentation. If a notebook contains only code with no results, mark its first cell **Slide** to present the source. Iocaste remembers slide zoom, heading depth and marker visibility locally, not the current step.

### Exporting slides as PDF

Choose **F10 → Presentation → Export Slides as PDF…**. The whole presentation is exported in widescreen 16:9, independent of zoom and scroll position. Try both layouts with [How tall is the wreck?](slides.ipynb):

- **Presentation** gives you 10 pages, one for each step. Earlier content stays in place as you turn the page. Explicit blank or repeated steps are kept.
- **Handout** gives you 5 pages, one for each completed slide or subslide, with all its answers visible.

**Auto** follows F5. You can group by headings instead, choose the heading levels, or show or hide code for this export. Speaker notes, skipped cells and saved hidden sources and outputs stay out of both layouts. Review visible results before sharing: they can repeat private text.

A PDF page can’t scroll. If a slide is too tall, the error identifies the slide and notebook cell. Split it with a **Slide** or **Subslide** marker, not a **Fragment**. For continuous pages, use [Export Report](OUTPUTS.md#export-a-report) instead. See [how figures are exported](OUTPUTS.md#slide-pdfs).

### Marking cells

Right-click either margin beside a single editable cell and choose **Slide Role**, or press **Ctrl+F10** on the active cell. For frequent changes, turn on **F10 → Presentation → Show Presentation Markers**. Click or right-click a marker to open its role menu directly.

| Role | What the audience sees |
|---|---|
| Continue | More content in the current step. |
| Slide | A new main slide. |
| Subslide | A new slide below the current one. |
| Fragment | A new step revealing this cell and following continuations together. |
| Speaker notes | Nothing. Notes belong to the preceding step, or the first step for leading notes. |
| Skip | Nothing. Skipping a heading excludes only that cell. |

A leading fragment is visible immediately. To start blank, mark an empty cell **Slide** before it. Explicit empty steps are kept, but a presentation must have something to show. Save roles in the notebook with **Ctrl+S**. They use Jupyter’s `metadata.slideshow.slide_type`. **Undo Cell Operation** reverses role changes. Splitting keeps the boundary on the first half and exclusions on both. Copying a whole cell copies its role. Merging cannot discard another boundary or combine different exclusions or visibility flags.

**Review before projecting.** Presenting takes a read-only snapshot of unsaved edits and committed results. It never starts a kernel, reconnects widgets or follows later updates. Images, math and small Data Resource or CSV tables can appear directly; other results use saved alternatives or a notice. Untyped and `text/plain` raw cells appear literally. A different target in either `metadata.format` or `metadata.raw_mimetype` keeps the raw content out of slides and slide PDFs. Use embedded images rather than HTML references to external files.

Saved hidden sources and outputs stay hidden in either mode; temporary editor folds don’t count. Malformed markers or ambiguous visibility stop playback and identify the cell. **These are not privacy controls.** Notes and excluded material remain in the file and can appear in other viewers or ordinary report exports.

## Finding and navigating

**Ctrl+Shift+P** opens Search Commands. Try `add cell`, `change cell type`, `add range`, `run selection` or `failed`. Type to filter, use the arrow keys to choose, then press Enter to run the command. Unavailable commands are dimmed. Commands such as clearing results, toggling recovery drafts or running code require an explicit choice: focus the row with the arrow keys and press Enter, or click it. Enter in the search field alone won’t run those commands. Escape cancels.

**Ctrl+G** takes a cell number, starting at 1 and counting every cell, even folded Markdown and raw cells. **Alt+Left** returns to a previous location, including where you scrolled before jumping away (up to 32 distinct locations). **F10 → Navigate** also offers **Last Edit**, **Running or Queued Cell** and **Last Failed Cell**. These follow cards across moves and forget deleted cards. During loading, a distant jump or **Select All Cells** can wait for more editors. Editing or a newer jump cancels the pending request. **Select All Cells** never selects just the loaded part. Whole-range structural operations can still take time.

Select cells **before** turning on **Selection** in Find or Replace. The search keeps those exact cells as you visit matches, skipping gaps even when searching outputs. If the structure changes, **Selection changed** disables replacement; turn the option off and back on to capture a new selection. Turn it off to search the entire notebook.

**Ctrl+F** searches literal text, including folded sections and Markdown previews. Choose **All sources**, **Code only**, **Markdown only** or **Outputs only**. With All sources, turn on **Outputs** to include results too. Use **Aa** for case-sensitive matching or **Word** for whole words. Enter and Shift+Enter visit matches, wrapping at the ends. Escape closes search. Closing without visiting a hit keeps your selection and reading position. Returning from **Open in Reader** resumes at the same match if the notebook and search are unchanged.

Output matches are read-only. Find searches committed previews (up to 32 KiB of text per cell), not live streams, pixels or every MIME alternative. **Open in Reader** searches the original output when the preview identifies one record. If several streams share a preview, or you need text beyond the preview, choose the record in [Output Options](OUTPUTS.md#inline-results) instead.

**Ctrl+H** adds replacement controls. Choose **Code only** to leave prose alone, or **Markdown only** to leave code alone. Select a match with Enter before using Replace. Replace All skips read-only cells and outputs. Undo text changes with **Ctrl+Z in each affected editor**. An interrupted Replace All keeps changes already made. Narrow the search if it exceeds 100,000 matches or 8 MiB of replacement insertions.

**Notebook Outline**, next to Open, lists Markdown headings, including underlined headings but not fenced code. Filter by title or include parent headings: `Station 08 Profile` distinguishes **Profile** under **Station 08** from other profiles. Filtering and clearing the search keep the highlighted heading while it still matches. Single-click a heading or use Tab and the arrow keys to select a section and see its name and runnable code count. **Run Section** runs that section, including subsections, without moving you there or unfolding it. **Go To**, Enter or a double-click navigates without running code. **Fold Section** hides the section’s body. Folding an unrelated section keeps your place and selection. If the fold would hide a selected cell, focus moves to the heading. Click **Show … folded cells** or choose **Unfold All** to reveal the body. A section ends at the next heading of the same or higher rank. When several headings share a cell they all target that cell; the last one defines its fold and section run. Folds are window-local, not saved. Selecting a range reveals any folded cells in it. Editing a heading or undoing the edit opens any folds that would hide selected cells, not unrelated folds between them.

## Editing cells

**Cell actions.** Right-click either margin beside a cell, its number or prompt, or unselected text in a Markdown preview. **Ctrl+F10** opens the same menu for the active cell. Source editors, selected text, links, equations, tables, results and live controls keep their own menus. In source text, **Shift+F10** opens the editor menu. The toolbar’s **Cell … of …** menu also has navigation and cell undo/redo. When space is tight, this menu and the kernel selector move together to a second row.

**Hover** over a cell to see **+ Code**, **+ Markdown**, Duplicate, Move Up/Down, **⋮** and a trash icon below it. Hovering alone never changes the selection. Using the bar or opening the cell menu on a selected cell keeps the group; on an unselected cell it targets that cell alone. For a group, the Duplicate and Delete tooltips and context menu show how many cells they affect. Delete asks for confirmation and is disabled if any target is running, queued or protected from deletion.

**Select cells** by clicking a prompt, editor or Markdown preview. Shift+click another cell or press **Alt+Shift+Up/Down** to replace the selection with one range, including both ends. Within the active editor Shift+click selects text instead. Ctrl+click toggles individual cells; Ctrl+Shift+click adds a range without dropping earlier selections.

**By number:** press **Ctrl+G**, enter a number, then use **Alt+A** to add that cell or **Alt+R** to remove it. **Alt+T** adds the range shown in the dialog. For example, start on 2, add 5 with **Ctrl+G → 5 → Alt+A**, then **Ctrl+G → 7 → Alt+T** adds cells 5 to 7. The selection is now **2, 5, 6 and 7**. Enter alone goes to the numbered cell instead. At least one cell stays selected. Escape in the notebook or a plain click returns to one cell. Ordinary Ctrl+C/X/V stay in the editor.

As you type, the notebook scrolls as needed to keep the caret visible, even when a status notice appears. GtkSourceView provides text undo/redo and syntax highlighting where an installed grammar matches. If the selected language has no grammar, Iocaste tries the language name and MIME type from the notebook’s `language_info` or, after startup, the kernel’s reply. This changes highlighting only. Opening a notebook never starts a kernel for highlighting.

- **Nonadjacent cells:** Copy, Cut, Duplicate, Delete, Run Selected Cells and Clear Selected Outputs skip the gaps. Insert Above goes before the first member; Insert Below, Paste and Duplicate go after the last. Move, merge and conversion require a contiguous selection; split requires one cell.

- **Copy Cells** puts plain source on the system clipboard. While Iocaste owns that clipboard, **Paste Cells Below** works across its windows with metadata, attachments and committed results. Paste and Duplicate assign fresh IDs where used. Cut is immediate; Delete asks first. No clipboard operation runs code.
- **Split at Cursor** works in a visible editor. **Merge Selected Cells** joins like types with a newline. Conversion, splitting and merging ask before dropping code results or counts. Operations that cannot preserve attachments, extra fields or later cells’ metadata are refused.
- **Changing cell type** leaves cells already of that type alone. They keep their caret, text history and later edits even when you undo or redo the conversion.
- **Undo Cell Operation** is separate from text undo. It covers insertion, movement, cut, deletion, paste, duplication, split, merge, conversion and presentation roles, not execution or clearing outputs. Unaffected editors retain their text history. Restored cells get new editors, not live display associations. Redoing a Markdown insertion puts the cell back in edit mode. Removing newer edits or results by undo/redo asks first. A new cell operation clears redo. History survives Save As, not closing or replacing the document. It keeps up to 64 operations with a 64 MiB estimated retention budget; the nearest inverse is kept even if larger.
- **Metadata:** `editable: false` blocks source edits and transforms; `deletable: false` blocks deletion, cut and merging the cell away. Neither forbids execution. `jupyter.source_hidden` and `jupyter.outputs_hidden` initially hide source and results; use **Show Source**, **Show Outputs**, Markdown **Edit**, or Find to reveal them without changing metadata. These are presentation hints, not security controls. Unknown types and sources that cannot safely be shown as GTK text (including embedded NULs) stay read-only.

## Running code

Install a Jupyter kernelspec for the language you want, for example ipykernel for Python, IJulia for Julia or IRkernel for R. Features such as completion, history and widgets depend on the kernel. [Missing a kernel?](#missing-kernels)

1. Choose **Select Kernel** and an installed kernel, or keep the notebook's saved selection. The menu and toolbar use the same short name, such as **Python 3**. If dropping a trailing parenthetical qualifier would make two names identical, both keep their full names. Identical full names also show IDs. Long names shorten in the middle. Hover over the selector for the full name and ID, or the saved ID if that kernel is unavailable. Iocaste never silently substitutes another kernel. Selecting a kernel updates `metadata.kernelspec` and highlighting, but does not start a process. Revert to Saved Selection undoes an unsaved choice.
2. Enter `6 * 7` and press **Ctrl+Enter**, or click **▶** beside the code. This button appears on hover or selection and runs only that cell. Run starts the kernel on demand. **Shift+Enter** advances to the next visible cell, adding a code cell at the end. **Alt+Enter** always inserts code immediately below the active cell. Both preview Markdown locally and skip raw content. **Ctrl+Enter** acts on the active cell without dropping the selection. To run the group, press **Ctrl+Shift+Enter** or click **Run Selected** in the toolbar. This skips gaps and is unavailable if none of the selected cells contain runnable, nonblank code.
3. Open the **Run** dropdown for Selected Cells, Section (including nested headings), Cells Above (excluding the active cell), From Here to End (including it), or All Code Cells. Once loading finishes, these commands queue nonblank, displayable code in document order, **including folded, hidden and read-only code**. **Restart Kernel and Run Through This Cell** includes the active cell and stops there. It and **Restart Kernel and Run All** require a running session. Confirmation discards its variables and pending work. The captured batch runs only after a successful restart. Only run notebooks and kernelspecs you trust: kernel code runs as your user.
4. Use the toolbar to interrupt. The kernel menu has Start, Restart and Shut Down actions. Shut down before changing kernels. Under **Cell … of … → Clear Outputs**, choose current, selected or all cells. All requires confirmation and is available once all cells are loaded and the kernel is offline or idle. Clearing removes results and counts, not source or variables. Save to persist the change.

Each window owns an independent execution queue (`src/execution.c`) and at most one session. The kernel starts in the notebook directory (the application working directory for untitled notebooks). Save As does not move a running process; restart to use the new directory. Cyllene uses signed messages over IPv4 loopback TCP, **not encryption**. This works with TCP-only kernels; ipykernel may print a warning. Startup uses Cyllene's 60-second default. By default, input requests are off and there is no execution deadline.

**Repeat Last Selection** reruns the code cells submitted by the last **Run Selected Cells**, using their current source and order. You can change the selection, move cells or clear outputs first. Blanking a member disables repeat; removing or replacing one invalidates the group, even if you undo the deletion. This history belongs to the open document and is not saved.

**While running:** a spinner beside the kernel selector means startup or restart. Beside visible code, a clock means queued, a spinner means running (including while output streams), and a red badge marks a failed run. Hover or select the failed cell to run it again. Click the busy/queued title to jump to the active cell or first queued cell. The timer starts at dispatch, not while waiting in the queue. Indicators, elapsed labels and the last failure target are local to this window, not notebook metadata.

**If a cell fails**, a brief notice reports the cell number and how many cells were skipped. Focus stays where it was. Only the rest of that batch is skipped, not separate submissions. Cells marked **Skipped** keep their previous outputs, counts and any failure badges. A folded section’s button shows how many cells inside it failed.

Choose **Go to Cell** in the notice or **F10 → Navigate → Last Failed Cell** to reveal the failed cell and any hidden outputs. **Alt+Left** takes you back. The jump is no longer available once you clear the outputs, delete the cell, start a retry, restart or shut down the kernel. For an error saved in the notebook, use [View Error](OUTPUTS.md#inline-results).

**Interactive input is opt-in.** In the kernel menu, turn on **Allow Input Prompts** before running trusted code. This limits **every** interactive execution to five minutes, including up to two minutes per prompt. Turn it off for longer jobs. Enter one line (up to 16 KiB) and press Enter or Send. **Interrupt and Stop Queue** or Escape at an active prompt requests an interrupt and drops **all** unsent cells in this window, even if the running code catches the interrupt. No answer is sent. A prompt that cannot be shown safely, including while reading, saving or using another dialog, is cancelled without explicitly stopping the queue. A timeout or failed interrupt can end the session. Replacing the notebook resets permission.

Iocaste masks password requests and does not append answers to source, outputs or drafts. **Masking is not encryption.** The kernel and notebook code receive the answer and can display, save or transmit it. Avoid secrets. Test only with dummy values.

**Kernel History…** requires an idle session and one editable, visible code editor. Nothing is fetched until **Load Recent**. The last ten raw inputs may include other notebooks or sessions using the same profile. Outputs are not requested. Choose a row to preview it. **Insert** replaces selected text or inserts at the caret, as one undoable edit without running it. Inserted text becomes ordinary notebook content, including in recovery drafts. Kernels may not support input or history.

If an idle kernel exits unexpectedly, Cyllene reaps it and cleans up its connection files. Iocaste switches to **Offline**, dismisses code assistance and shows an error without waiting for another cell. Your edits and completed outputs remain intact. **Run** or **Start** opens a fresh session; variables from the old process are gone. A hung but still-running kernel does not trigger an exit notification. If **Interrupting…** persists, use **Restart** to start fresh. This discards the pending work and live variables. Cyllene follows the kernel registration’s `interrupt_mode` setting; it does not guess from the language.

- Each submission captures source and stable cell identity. Moving cells or editing code does not change pending requests. Deletion, transformation and clearing are disabled for pending cells. Interrupt clears unsent work and requests a recoverable interrupt; interrupt during startup cancels the launch. If a widget callback is interrupted, a cell already submitted behind it can still run. Restart waits for shutdown before starting a fresh session.
- Output handling (`src/output.c`) keeps live previews separate from committed results. Completion, including a normal cell error, replaces outputs and execution count together. Shutdown, restart or transport failure discards unfinished output and restores the previous results.
- After a run here, Iocaste warns if the code differs from the submitted source, even when the run returned a count but no output. Restore the source, rerun or clear outputs to dismiss the notice. For saved results, the comparison starts with the source as opened. It can’t prove what ran or what values the kernel holds.
- `clear_output` supports immediate and deferred clearing. `update_display_data` can also update earlier cells in the same live session. Earlier results change on completion of the updating request, retaining their order, result types and counts. Save keeps the updated data and metadata, not the transient IDs. Rerunning, clearing or deleting the target retires it. Restart, shutdown and reopening discard live associations.

### Missing kernels

**No kernels found** means Iocaste found no registrations. **Kernel unavailable** means it found other kernels but not the selected ID. The saved ID stays visible until you choose a replacement.

Check `cyllene list` in the shell where you expect the kernel to be available. If the kernelspec is in an activated Python virtual environment, add its Jupyter **data directory**, not its `kernels/` subdirectory:

```sh
export JUPYTER_PATH="$VIRTUAL_ENV/share/jupyter${JUPYTER_PATH:+:$JUPYTER_PATH}"
cyllene list
```

Once the ID appears in the first column, close all Iocaste windows and launch `iocaste` from that same shell. See [Cyllene’s discovery paths](https://github.com/coxackie/cyllene/blob/main/docs/GUIDE.md#run-a-local-kernel) if it’s still missing.

## Code assistance

Select a kernel, choose **Start Kernel** or run a cell, and wait for **Idle**. Focus an editable code cell. Use the main menu’s **Code Assistance** submenu or these shortcuts:

| Shortcut | Action |
|---|---|
| Ctrl+Space | Show completions in kernel order. Use ↑/↓ and Enter, or click a match. Ctrl+Z undoes the entire replacement. |
| Ctrl+I / Ctrl+Shift+I | Quick / full inspection. Click the plain-text help or press F6 to select and copy it. |
| Ctrl+Alt+Enter | Insert Indented Newline. With no selection, insert a newline and the exact suggested spaces/tabs at the caret only if the kernel reports incomplete code with nonempty indentation within two seconds. Otherwise leave the text alone. |
| Escape | Dismiss pending or visible assistance and return to editing. |

For example, with Python, define `def square(x): return x * x` in one cell. In another, type `squa`, press Ctrl+Space, choose `square`, then press Ctrl+I. Suggestions depend on the running kernel and its current definitions.

The editor integration (`src/assist.c`) sends the **whole unchanged cell** to the existing session, including text after the caret. A completion can replace part of a token on either side of the caret. Help is selectable literal text, not executable markup. Lookups wait up to 20 seconds without blocking GTK. Editing, moving the caret or selection, leaving the editor, starting another query, running, saving or restarting invalidates previous replies. The actions never launch a kernel, run a cell or change outputs and counts. Only accepted edits modify the source. Ordinary Enter, Tab and Shift+Tab stay local; Enter accepts a visible completion. The Ctrl+Space and Ctrl+Shift+I overrides are scoped to code cells, not Markdown or raw cells.

## Saving and recovery

**Ctrl+S works during execution.** Save captures the source and last completed outputs at the time of the request, not a partial stream, pending code or live widget state. If new results or a delayed paste arrive during the write, the dot stays on: save again to include them. Editing pauses during the file write, but the kernel continues and Interrupt remains available. Close asks before stopping active work even in a clean notebook. Save on close waits for shutdown; it does not finish a queue.

Even with no edits, **Save** checks the file against the last opened or saved bytes. If the folder is busy, try again or use **Save As**. If the original has changed, disappeared or cannot be verified, Save stops rather than replacing it. The title flags the problem, recovery drafts remain eligible and closing offers **Save As** even if you undo all edits. Use a new filename to keep your copy before comparing versions.

When replacing a notebook, Iocaste preserves its owner, group and ordinary permissions or refuses the save. This includes refusing files with extended POSIX access lists (ACLs) or a replacement that would inherit one. If the filesystem cannot stage an unnamed file, Iocaste also refuses to replace a notebook with group or other permissions. Use **Save As** to create a private copy instead. A process killed during a save can leave a hidden plaintext `.iocaste-*` staging file in the destination directory.

**Recovery drafts are not backups or autosaves of your original.** In a normal Linux login Iocaste keeps a separate draft after about two seconds without edits and targets a checkpoint every 15 seconds during continuous edits. New checkpoints wait during a save. Work since the last completed checkpoint can be lost. Saving or undoing back to a clean state removes the draft, as does explicitly discarding changes. Undo alone doesn’t resolve a conflict with the original. If Iocaste can’t remove the draft when closing, choose **Retry** or **Keep Open**. **Close and Leave Draft** closes the window without deleting the draft. It may still be recoverable and may not contain your latest changes.

- After a crash, relaunch **during the same login**. **Recover Copy** opens an unsaved offline notebook. The draft may be older than the original on disk. Use Save As to a **new** filename. **Later** keeps the draft for another launch; **Discard Draft** deletes it. The displayed origin is a label only, not a destination or a comparison with current disk contents. A crash immediately after a save can leave a duplicate.
- Drafts contain plaintext notebook contents, including outputs, in private directories under `/run/user/<uid>/iocaste-drafts/`. They are accessible to programs running as you and may disappear on logout or reboot. There is no fallback to the notebook folder, home or shared temporary storage. Turn off **Keep Recovery Drafts** in the main menu to remove the current window’s draft. A recovered copy keeps its draft until saved or discarded. Start the application with `IOCASTE_DISABLE_RECOVERY=1` to skip both scanning and writing for that process.
- Limits: 32 MiB per record including its header, 128 MiB total including temporary writes, 32 records. Conservative size checks may skip a smaller notebook. An unavailable runtime directory or a failed checkpoint does not prevent manual Save. If a checkpoint fails, a banner tells you whether there is a previous draft or no confirmed copy. **Save manually.** Iocaste retries the same revision after about a minute; a new edit resumes the normal checkpoint schedule. At startup, verified unfinished first writes can be removed. Files that cannot be verified are left in place and can still count against the quota.
