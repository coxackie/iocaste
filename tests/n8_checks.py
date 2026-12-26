"""AT-SPI assertions and captures for n8-desktop.py's private Xwayland display."""

import json
import re
import sys
from itertools import combinations
from pathlib import Path

from n8_ui import Atspi, bounds, desktop, find, state, tree, wait

COUNT = 1234567890123456789
FIRST = 'Markdown cell 1 of 6, preview'
FOURTH = 'Markdown cell 4 of 6, preview'
FIND = 'Find in notebook'


def notebook() -> dict:
    cells = [
        {'cell_type': 'markdown', 'source': '# Alpha'},
        {'cell_type': 'code', 'source': 'sample = 42', 'execution_count': COUNT,
         'outputs': [{'output_type': 'stream', 'name': 'stdout', 'text': 'first result\n'},
                     {'output_type': 'stream', 'name': 'stderr', 'text': 'second result\n'}]},
        {'cell_type': 'raw', 'source': 'raw text'},
        {'cell_type': 'markdown', 'source': '# Bravo'},
        {'cell_type': 'code', 'source': 'needle = 7', 'execution_count': 7,
         'outputs': [{'output_type': 'stream', 'name': 'stdout', 'text': 'answer\n'}]},
        {'cell_type': 'code', 'source': 'locked', 'execution_count': None, 'outputs': [],
         'metadata': {'editable': False, 'jupyter': {'source_hidden': True}}},
    ]
    for i, cell in enumerate(cells):
        cell['id'] = f'n8-{i}'
        cell.setdefault('metadata', {})
    return {'nbformat': 4, 'nbformat_minor': 5, 'cells': cells, 'metadata': {}}


def toolbar(bar):
    x, y, w, h = bounds(bar)
    buttons = {n.get_name(): bounds(n) for n in tree(bar) if n.get_role_name() == 'button'}
    assert {'Insert Code Below', 'Insert Cell Below', 'Cell Actions', 'Interrupt Kernel'} <= buttons.keys(), buttons
    assert any(name.startswith('Run Options') for name in buttons), buttons
    for name, (a, b, width, height) in buttons.items():
        assert name and width > 0 and height > 0 and x <= a and y <= b, buttons
        assert a + width <= x + w and b + height <= y + h, buttons
    for first, second in combinations(buttons.values(), 2):
        a, b, aw, ah = first
        c, d, cw, ch = second
        assert a + aw <= c or c + cw <= a or b + ah <= d or d + ch <= b, buttons


def menus(ui):
    with ui.open('menus', notebook(), 'large'):
        ui.resize(640, 600)
        ui.focused(FIRST, 'grouping', 'Enter')
        ui.press('F6', 'Insert Code Below', 'button')
        ui.press('Tab', 'Insert Cell Below', 'toggle button')
        ui.press('space', 'Insert Code Below', 'menu item')
        ui.expect('Insert Markdown Below', 'menu item')
        ui.shot('insert')
        ui.press('Escape', 'Insert Cell Below')
        ui.press('Tab', 'Edit', description='Markdown')
        run = ui.press('Tab', role='toggle button').get_name()
        assert run.startswith('Run Options'), run
        ui.press('space', 'Preview and Advance', 'menu item')
        ui.expect('Run All Code Cells', 'menu item')
        ui.expect('Run Section', 'menu item')
        ui.shot('run')
        ui.press('Escape', run)
        ui.press('Tab', 'Cell Actions')
        ui.press('space', 'Navigate and Select', 'menu item')
        ui.shot('cells')
        ui.key('Right')
        ui.expect('Next Cell', 'menu item')
        ui.expect('Extend Selection Down', 'menu item')
        ui.shot('navigate')
        ui.press('Left', 'Navigate and Select')
        ui.press('Escape', 'Cell Actions')
        ui.press('Tab', 'Select Kernel', description='Kernel Controls')
        ui.press('space', role='menu item')
        ui.expect('Restart', 'menu item')
        ui.expect('Allow Input Prompts', 'menu item')
        ui.expect('Kernel History…', 'menu item')
        ui.shot('kernel')
        ui.press('Escape', 'Select Kernel')
        ui.press('Escape', FIRST)
        ui.press('F10', 'New Notebook', 'menu item')
        ui.expect('Notebook Outline…', 'menu item')
        ui.expect('Navigate', 'menu item')
        ui.expect('Export HTML Report', 'menu item')
        ui.expect('Find in Notebook…', 'menu item')
        ui.expect('Keyboard Shortcuts', 'menu item')
        ui.shot('main')
        ui.press('Escape', 'Main Menu (F10)')
        ui.press('F6', FIRST)
        ui.key('Ctrl+Shift+slash')
        ui.expect('Keyboard Shortcuts')
        ui.expect('Toggle Reading Mode')
        ui.shot('shortcuts')
        for letter in 'undo':
            ui.key(letter)
        ui.expect('Undo Cell Operation')
        ui.shot('shortcuts-search')
        ui.key('Escape')
        ui.press('Escape', FIRST)


def navigation(ui):
    book = notebook()
    book['metadata']['kernelspec'] = {'name': 'a-long-saved-kernel-identifier', 'display_name': 'Long kernel'}
    with ui.open('navigation', book, 'large'):
        ui.resize(640, 600)
        ui.focused(FIRST, description='Enter')
        editor = ui.press('Return', 'Markdown cell 1 of 6', 'text')
        assert state(editor, Atspi.StateType.EDITABLE)
        ui.shot('markdown-edit')
        ui.press('Ctrl+Return', FIRST)
        ui.shot('markdown-preview')
        desc = f'Execution {COUNT}, 2 outputs'
        code = ui.press('Shift+Return', 'Code cell 2 of 6', 'text', desc)
        card = ui.expect('Code cell 2 of 6', 'grouping')
        assert desc in card.get_description()
        marker = find(tree(card), '↳', 'label')
        assert marker and marker.get_description() == '2 outputs'
        x, y, w, h = bounds(find(tree(card), f'[{COUNT}]'))
        run = find(tree(card), 'Run Cell', 'button')
        assert run and state(run, Atspi.StateType.SHOWING) and fits(run, bounds(card)), 'missing inline Run Cell'
        rx, ry, rw, rh = bounds(run)
        a, b, width, height = bounds(code)
        assert rx + rw <= a and b <= ry and ry + rh <= b + height, 'Run Cell not beside code'
        assert bounds(card)[0] <= x and x + w <= a + width and y + h <= b, 'long count not stacked above source row'
        toolbar(ui.expect('Notebook', 'tool bar'))
        ui.shot('long-count')
        ui.press('Alt+Shift+Down', 'Raw cell 3 of 6')
        ui.expect('Cells 2–3 of 6', 'label')
        ui.press('Alt+Shift+Down', FOURTH)
        ui.expect('Cells 2–4 of 6', 'label')
        ui.shot('selection')
        ui.press('F6', 'Insert Code Below')
        ui.press('F6', FOURTH)
        ui.expect('Cells 2–4 of 6', 'label')
        ui.press('Alt+Shift+Up', 'Raw cell 3 of 6')
        ui.expect('Cells 2–3 of 6', 'label')
        ui.press('Escape', 'Raw cell 3 of 6')
        ui.expect('Cell 3 of 6', 'label')
        ui.press('Alt+Up', 'Code cell 2 of 6', 'text', desc)
        ui.press('Ctrl+g', 'Cell number')
        ui.key('4')
        ui.press('Return', FOURTH)
        ui.press('Alt+Left', 'Code cell 2 of 6', 'text', desc)
        ui.press('Ctrl+g', 'Cell number')
        ui.key('4')
        ui.press('Alt+a', FOURTH)
        ui.expect('2 of 6 selected', 'label')
        ui.press('F6', 'Insert Code Below')
        ui.key('Ctrl+F10')
        ui.expect('Copy Cells', 'menu item')
        ui.press('Escape', FOURTH)
        ui.expect('2 of 6 selected', 'label')


def quick_actions(ui):
    book = notebook()
    with ui.open('cell-actions', book):
        ui.resize(640, 600)
        source = ui.expect('Code cell 2 of 6', 'text')
        raw = ui.expect('Raw cell 3 of 6', 'text')
        preview = ui.expect(FOURTH, 'grouping')
        geometry = bounds(raw)
        ui.pointer(source)
        duplicate = ui.expect('Duplicate', 'button')
        ui.expect('Run Cell', 'button')
        sep = ui.expect('Code cell 2 of 6', 'grouping')
        _, y, _, h = bounds(sep)
        _, top, _, height = bounds(duplicate)
        assert y + h <= top and top + height <= bounds(raw)[1], 'quick actions overlap content'
        assert bounds(raw) == geometry, 'hover moved an editor'
        ui.shot('quick-actions')
        ui.pointer(source, 1)
        ui.pointer(preview, 1, ctrl=True)
        ui.expect('2 of 6 selected', 'label')
        ui.pointer(raw, 1, ctrl=True)
        ui.expect('Cells 2–4 of 6', 'label')
        ui.pointer(raw, 1, ctrl=True)
        ui.expect('2 of 6 selected', 'label')
        ui.pointer(source)
        ui.shot('disjoint')
        assert not state(ui.expect('Move Up', 'button'), Atspi.StateType.SENSITIVE)
        ui.pointer(ui.expect('Cell Actions (Ctrl+F10)', 'button'), 1)
        ui.expect('Copy Cells', 'menu item')
        assert not find(ui.nodes(), 'Move or Merge', 'menu item')
        ui.shot('cell-menu')
        ui.key('Escape')
        ui.expect('2 of 6 selected', 'label')
        ui.pointer(source)
        ui.pointer(ui.expect('Duplicate', 'button'), 1)
        ui.expect('Cells 5–6 of 8', 'label')
        ui.key('Ctrl+Alt+z')
        ui.expect('2 of 6 selected', 'label')
        ui.key('Ctrl+F10')
        ui.expect('Copy Cells', 'menu item')
        ui.key('Escape')
        ui.key('Escape')
        ui.pointer(ui.expect('Raw', 'label'), 3)
        ui.expect('Duplicate Cell', 'menu item')
        ui.key('Escape')
        ui.expect('Cell 3 of 6', 'label')
        # Undo can leave the first heading above the viewport.
        ui.pointer(ui.expect('Code cell 5 of 6', 'text'), 1, ctrl=True, shift=True)
        ui.expect('Cells 3–5 of 6', 'label')
        ui.key('Ctrl+Shift+r')
        ui.expect('Exit Reading Mode', 'label')
        ui.pointer(ui.expect('Raw', 'label'))
        assert not find(ui.nodes(), 'Duplicate', 'button')


def quick_delete(ui):
    book = notebook()
    book['cells'][2]['metadata']['deletable'] = False
    with ui.open('cell-delete', book):
        ui.resize(640, 600)
        source = ui.expect('Code cell 2 of 6', 'text')
        locked = ui.expect('Raw cell 3 of 6', 'text')
        ui.pointer(locked)
        assert not state(ui.expect('Delete Cell', 'button'), Atspi.StateType.SENSITIVE)
        ui.pointer(locked, 1, ctrl=True)
        ui.pointer(ui.expect(FIRST, 'grouping'))
        assert not state(ui.expect('Delete 2 Cells', 'button'), Atspi.StateType.SENSITIVE)
        ui.pointer(source)
        trash = ui.expect('Delete Cell', 'button')
        assert state(trash, Atspi.StateType.SENSITIVE)
        ui.pointer(trash, 1)
        ui.expect('Delete Cell?')
        ui.key('Escape')
        ui.expect('Cell 2 of 6', 'label')
        ui.pointer(ui.expect(FOURTH, 'grouping'), 1, ctrl=True)
        ui.expect('2 of 6 selected', 'label')
        ui.pointer(source)
        trash = ui.expect('Delete 2 Cells', 'button')
        more = ui.expect('Cell Actions (Ctrl+F10)', 'button')
        assert bounds(more)[0] + bounds(more)[2] < bounds(trash)[0]
        assert fits(trash, bounds(ui.expect(None, 'scroll pane')))
        ui.pointer(trash)
        ui.shot('delete-hover')
        ui.pointer(trash, 1)
        ui.expect('Delete 2 Cells?')
        ui.key('Alt+d')
        ui.expect('Raw cell 2 of 4', 'text')
        ui.expect('Code cell 3 of 4', 'text')
        ui.key('Ctrl+Alt+z')
        ui.expect('2 of 6 selected', 'label')
        ui.expect('Raw cell 3 of 6', 'text')
        restored = ui.expect('Code cell 2 of 6', 'grouping')
        assert f'Execution {COUNT}, 2 outputs' in restored.get_description()
        assert find(tree(restored), 'first result\n[stderr] second result\n', 'label')


def search(ui):
    with ui.open('outline', notebook()):
        ui.press('Ctrl+Shift+o', 'Find a heading', 'entry', 'Enter')
        ui.expect('Fold Section', 'button')
        ui.shot('outline')
        for letter in 'bravo':
            ui.key(letter)
        ui.expect('Cell 4', 'label')
        ui.press('Return', FOURTH)
        ui.expect('Cell 4 of 6', 'label')
        ui.press('Ctrl+Shift+o', role='entry')
        ui.press('Escape', 'Notebook Outline')
        ui.press('Escape', FOURTH)

    with ui.open('find', notebook()):
        assert 'find' in ui.window_actions()
        ui.press('Ctrl+Shift+o', role='entry')
        ui.key('Tab')
        ui.key('Tab')
        ui.press('Tab', 'Fold Section')
        ui.press('space', FIRST)
        ui.press('Alt+Down', FOURTH)
        ui.press('Alt+Up', FIRST)
        ui.press('Ctrl+f', FIND, 'text')
        for letter in 'sample':
            ui.key(letter)
        ui.expect('1 match', 'label')
        ui.press('Return', FIND)
        ui.expect('1 / 1', 'label')
        ui.expect('Cell 2 of 6', 'label')
        ui.shot('find')
        match = ui.press('Escape', 'Code cell 2 of 6', 'text')
        assert Atspi.Text.get_n_selections(match) == 1
        span = Atspi.Text.get_selection(match, 0)
        assert Atspi.Text.get_text(match, span.start_offset, span.end_offset) == 'sample'
        ui.press('Alt+Down', 'Raw cell 3 of 6')
        ui.press('Alt+Down', FOURTH)
        ui.press('Alt+Down', 'Code cell 5 of 6', 'text', 'Execution 7, 1 output')
        ui.press('Alt+Down', 'Show Source', 'button')
        ui.expect('Cell 6 of 6', 'label')
        ui.shot('hidden')
        locked = ui.press('space', 'Code cell 6 of 6, read-only', 'text', 'No execution count, 0 outputs')
        assert not state(locked, Atspi.StateType.EDITABLE)


def result(ui, producers):
    formula = producers['cells'][3]
    latex = formula['outputs'][0]['data']['text/latex']
    with ui.open('formula', dict(producers, cells=[formula])):
        ui.focused('Code cell 1 of 1', 'text', 'Execution 3, 1 output')
        image = ui.press('Ctrl+Tab', role='image', description=latex)
        assert 'Shift+F10' in image.get_name()
        ui.press('Shift+F10', 'Copy LaTeX', 'menu item')
        ui.expect('Copy Plain Text', 'menu item')
        ui.shot('formula-menu')
        ui.press('Escape', role='image', description=latex)


def luminance(rgb):
    def linear(c):
        c /= 255
        return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
    r, g, b = map(linear, rgb)
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def contrast(image, viewport, label):
    # GTK's window coordinates include a CSD offset. Align the centered scroll
    # pane with the capture, then inset the rail to exclude shadows and dividers.
    vx, _, vw, _ = viewport
    inset = (image.width - vw) // 2 - vx
    x, y, w, h = bounds(label)
    x += inset
    y += inset
    crop = image.crop((x + 5, y + 4, x + w - 5, y + h - 4))
    colors = crop.getcolors(crop.width * crop.height)
    fill = luminance(max(colors)[1]) + 0.05
    ink = [luminance(rgb) + 0.05 for _, rgb in colors]
    return max(max(ink) / fill, fill / min(ink))


def fits(node, viewport):
    vx, vy, vw, vh = viewport
    x, y, w, h = bounds(node)
    return w > 0 and h > 0 and vx <= x and x + w <= vx + vw and vy <= y and y + h <= vy + vh


def layout(ui, producers, theme):
    with ui.open('m9-producers', producers, theme):
        for width, height in ((920, 700), (1280, 700), (640, 600)):
            if width != 920:
                ui.resize(width, height)
            nodes = list(ui.nodes())
            viewport = bounds(find(nodes, role='scroll pane'))
            cards = [n for n in nodes if re.fullmatch(r'\w+ cell \d+ of 38', n.get_name())
                     and n.get_role_name() == 'grouping']
            assert len(cards) >= 4 and cards[3].get_name() == 'Code cell 4 of 38'
            complete = [n for n in cards if fits(n, viewport)]
            code = find(nodes, 'Code cell 2 of 38', 'text')
            usable = bounds(code)[2] - 24  # GtkTextView side margins, as in N1.
            image = ui.shot(f'm9-producers-{theme}')
            ratios = {label: contrast(image, viewport, find(tree(cards[1]), label, 'label'))
                      for label in ('[1]', '↳')}
            print(f'{theme} {width}×{height}: {usable}px code, {len(complete)} whole cells, '
                  f"[1] {ratios['[1]']:.2f}:1, ↳ {ratios['↳']:.2f}:1 (strongest ink)")
            assert min(ratios.values()) >= 4.5, ratios
            toolbar(find(nodes, 'Notebook', 'tool bar'))
            if theme == 'light' and width >= 920:
                assert usable >= (796 if width == 920 else 1000), usable
                assert len(complete) >= 4 and cards[3] in complete
                formula = find(tree(cards[3]), role='image')
                assert formula and fits(formula, viewport), 'first saved formula missing or clipped'


def reading(ui):
    # Use ordinary editable cells, not metadata-hidden source. The output is
    # already present before entry, so reading mode must fold the input itself.
    book = notebook()
    book['cells'] = [book['cells'][0], book['cells'][4]]
    with ui.open('reading', book):
        assert 'reading' in ui.window_actions(), 'missing win.reading'
        ui.focused('Markdown cell 1 of 2, preview')
        assert state(ui.expect('Code cell 2 of 2', 'text'), Atspi.StateType.EDITABLE)
        ui.key('Ctrl+Shift+r')
        leave = ui.expect('Exit Reading Mode', 'label')
        frame = bounds(find(ui.nodes(), role='frame'))
        assert state(leave, Atspi.StateType.SHOWING) and fits(leave, frame)
        preview = ui.focused(role='grouping')
        assert preview.get_name().startswith('Markdown cell 1 of 2') and 'preview' in preview.get_name()
        assert not state(preview, Atspi.StateType.EDITABLE)
        card = next((n for n in ui.nodes() if n.get_role_name() == 'grouping'
                     and n.get_name().startswith('Code cell 2 of 2')), None)
        assert card, 'missing accessible code cell in reading mode'
        output = find(tree(card), 'answer\n', 'label')
        viewport = bounds(find(ui.nodes(), role='scroll pane'))
        assert output and state(output, Atspi.StateType.SHOWING) and fits(output, viewport), 'saved output hidden'
        assert not find(tree(card), role='text'), 'source should start folded'
        assert not find(tree(card), 'needle = 7'), 'source visible as a label'
        ui.shot('reading')
        ui.press('Return', preview.get_name(), 'grouping')
        current = ui.press('Alt+Down', 'Show Source', 'button', 'Code cell 2 of 2')
        assert current in list(tree(card)), current.get_name()
        ui.press('Ctrl+f', FIND, 'text')
        for letter in 'needle':
            ui.key(letter)
        ui.press('Return', FIND)
        ui.expect('1 / 1', 'label')
        ui.shot('reading-find')
        source = ui.press('Escape', 'Code cell 2 of 2, read-only', 'text')
        assert not state(source, Atspi.StateType.EDITABLE)
        for chord in ('x', 'Ctrl+h', 'Shift+Return', 'Ctrl+z', 'Ctrl+Shift+d', 'Ctrl+Shift+i'):
            ui.press(chord, 'Code cell 2 of 2, read-only', 'text')
        assert Atspi.Text.get_text(source, 0, -1) == 'needle = 7'
        ui.press('F6', 'Exit Reading Mode')
        ui.press('space', 'Code cell 2 of 2', 'text')
        wait('exit reading mode', lambda: not find(ui.nodes(), 'Exit Reading Mode', 'label'))
        assert state(ui.expect('Code cell 2 of 2', 'text'), Atspi.StateType.EDITABLE)


def reading_undo(ui):
    with ui.open('undo', notebook()):
        ui.press('Alt+Down', 'Code cell 2 of 6')
        ui.key('x')
        ui.press('Ctrl+Shift+r', 'Show Source')
        code = ui.press('space', 'Code cell 2 of 6, read-only')
        assert not state(code, Atspi.StateType.EDITABLE)
        for chord in ('Ctrl+z', 'Ctrl+a', 'Tab'):
            ui.key(chord)
        assert Atspi.Text.get_text(code, 0, -1) == 'xsample = 42'
        code = ui.press('Ctrl+Shift+r', 'Code cell 2 of 6')
        ui.key('Ctrl+z')
        assert Atspi.Text.get_text(code, 0, -1) == 'sample = 42'


def run():
    modes = sys.argv[1:]
    with desktop() as ui:
        producers = json.loads(Path('m9-producers.ipynb').read_text())
        if 'keys' in modes:
            menus(ui)
            navigation(ui)
            quick_actions(ui)
            quick_delete(ui)
            search(ui)
            result(ui, producers)
        if 'layout' in modes:
            for theme in ui.themes:
                layout(ui, producers, theme)
        if 'reading' in modes:
            reading(ui)
            reading_undo(ui)
