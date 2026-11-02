"""Check complete frame groups under the probe's controlled GPU backpressure."""
import argparse
import json
import statistics
from pathlib import Path


def validate(path,extended=False):
    rows = [json.loads(line) for line in path.read_text(encoding='utf-8').splitlines()]
    frequency = next(row['qpc_frequency'] for row in rows if 'qpc_frequency' in row)
    begins = [row for row in rows if row.get('kind') == 'enabler.display_begin']
    prepared = {row['frame']: row['qpc'] for row in rows if row.get('kind') == 'frame'}
    evidence = {}
    for factor in ((2,3,5,6) if extended else (2,3,4)):
        inside, between = [], []
        for left, right in zip(begins, begins[1:]):
            if left['b'] != factor or right['b'] != factor:
                continue
            # Exclude the probe's explicit resize, warmup and capture-detach
            # transitions. This checks steady GPU backpressure, not setup time.
            if any(r['frame'] <= 8 or 46 <= r['frame'] <= 51 or 68 <= r['frame'] <= 74
                   or (extended and (80 <= r['frame'] <= 84 or r['frame']>=120)) for r in (left, right)):
                continue
            elapsed = (right['qpc'] - left['qpc']) * 1000 / frequency
            (inside if left['frame'] == right['frame'] else between).append(elapsed)
        assert min(len(inside), len(between)) >= 8, f'Missing {factor}X cadence coverage'
        within = statistics.median(inside)
        boundary = statistics.median(between)
        ratio = boundary / within
        period = within * (factor - 1) + boundary
        assert 24 <= period <= 45, f'GPU backpressure missing or excessive throttling: {period} ms'
        assert .8 <= ratio <= 1.25, f'{factor}X compressed groups: inside={within:.3f} ms, boundary={boundary:.3f} ms, ratio={ratio:.3f}'
        ages = [(row['qpc'] - prepared[row['frame']]) * 1000 / frequency for row in begins
                if row['b'] == factor and row['a'] == 0 and row['frame'] in prepared
                and row['frame'] > 8 and (not extended or not (80<=row['frame']<=84 or row['frame']>=120)) and not 38 <= row['frame'] <= 51 and not 60 <= row['frame'] <= 74]
        assert len(ages) >= 8, f'Missing {factor}X queue-age coverage'
        age = statistics.median(ages)
        assert 0 <= age <= period * 1.75, f'{factor}X frame aged in output queue: {age:.3f} ms vs {period:.3f} ms source'
        evidence[factor] = dict(within_ms=within, boundary_ms=boundary,
                                boundary_ratio=ratio, source_period_ms=period, prepare_to_first_present_ms=age)
    assert any(row.get('kind') == 'enabler.gpu_cadence' and row['a'] > 24 for row in rows), 'GPU completion timing was not exercised'
    assert any(row.get('kind') == 'enabler.input_wait' and row['a'] > 1 for row in rows), 'Early queue backpressure was not exercised'
    return dict(passed=True, scope='CPU submission cadence under controlled GPU backpressure; not scanout', factors=evidence)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('recording', type=Path)
    parser.add_argument('--extended',action='store_true')
    args = parser.parse_args()
    print(json.dumps(validate(args.recording,args.extended), indent=2))
