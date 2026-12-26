"""Print the synthetic stations notebook used by the run and workflow tests."""

from inspect import getsource
import json


def spark(levels):
    points = ' '.join(f'{20 + i * 50},{110 - v}' for i, v in enumerate(levels))
    svg = (f'<svg xmlns="http://www.w3.org/2000/svg" width="340" height="120">'
           f'<polyline fill="none" stroke="#3584e4" stroke-width="3" points="{points}"/></svg>')
    return {'image/svg+xml': svg, 'text/plain': f'Levels: {levels}'}


def stations():
    """One setup cell, then nine independent 11-cell sections with synthetic readings."""
    cells = []
    count = 0

    def add(source, *, markdown=False, result=None, stream=None, data=None, **metadata):
        nonlocal count
        cell = dict(id=f'weekly-{len(cells) + 1:03}', metadata=metadata,
                    cell_type='markdown' if markdown else 'code', source=source)
        if not markdown:
            count += 1
            outputs = []
            if result is not None:
                outputs.append(dict(output_type='execute_result', execution_count=count,
                                    metadata={}, data={'text/plain': repr(result)}))
            if stream is not None:
                outputs.append(dict(output_type='stream', name='stdout', text=stream))
            if data is not None:
                outputs.append(dict(output_type='display_data', metadata={}, data=data))
            cell.update(execution_count=count, outputs=outputs)
        cells.append(cell)

    add('from IPython.display import display\n\n' + getsource(spark), tags=['setup'])
    for station in range(1, 10):
        title = '# Weekly water levels\n\n' if station == 1 else ''
        add(f'{title}## Station {station:02}\n\nSynthetic readings in **cm**, Monday to Sunday.', markdown=True)
        levels = [station * 5 + k for k in (5, 23, 8, 16, 37, 13, 3)]
        flags = dict(editable=False, deletable=False, jupyter={'source_hidden': True}) if station == 2 else {}
        add(f'station = {station}\nlevels = {levels}', tags=['readings'], **flags)
        add('### Summary\n\nCompute the average and the two extremes.', markdown=True)
        add('mean = sum(levels) / len(levels)\nmean', result=sum(levels) / len(levels))
        add('low, high = min(levels), max(levels)\nlow, high', result=(min(levels), max(levels)))
        add('### Profile\n\nCompare the peak with the rest of the week.', markdown=True)
        add('display(spark(levels), raw=True)', data=spark(levels))
        add('max(levels) - min(levels)', result=max(levels) - min(levels))
        flags = dict(collapsed=True, scrolled=True, jupyter={'outputs_hidden': True}) if station == 2 else {}
        add('print(f"S{station:02} peak: {high} cm")', stream=f'S{station:02} peak: {max(levels)} cm\n', **flags)
        add('assert low <= mean <= high')
        add('The peak falls on **Friday**.', markdown=True)
    return dict(nbformat=4, nbformat_minor=5, cells=cells,
                metadata={'kernelspec': dict(name='python3', language='python', display_name='Python 3'),
                          'n0': {'synthetic': True, 'units': 'cm'}})


if __name__ == '__main__':
    print(json.dumps(stations()))
