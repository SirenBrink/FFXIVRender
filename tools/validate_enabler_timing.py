"""Check generated-frame submission spacing; this does not measure scanout."""
import argparse
import json
from pathlib import Path

def validate(path):
    rows=[json.loads(line) for line in path.read_text(encoding='utf-8').splitlines()]
    frequency=next(row['qpc_frequency'] for row in rows if 'qpc_frequency' in row)
    periods={row['frame']:row['c'] for row in rows if row.get('kind')=='enabler.queue_wait'}
    periods.update({row['frame']:row['b'] for row in rows if row.get('kind')=='enabler.gpu_cadence'})
    begins=[row for row in rows if row.get('kind')=='enabler.display_begin']
    checks={2:[],3:[],4:[]}
    for left,right in zip(begins,begins[1:]):
        if left['frame']!=right['frame'] or right['a']!=left['a']+1:continue
        factor=int(left['b'])
        if factor not in checks:continue
        wanted=periods[left['frame']]/factor
        measured=(right['qpc']-left['qpc'])*1000/frequency
        assert measured+.25>=wanted, f'Catch-up burst at frame {left["frame"]}: {measured:.3f} ms, expected at least {wanted:.3f} ms'
        checks[factor].append(measured)
    assert all(len(values)>=10 for values in checks.values()),'Missing 2X/3X/4X timing coverage'
    return {'passed':True,'scope':'Present submission spacing, not display scanout','intervals_checked':{factor:len(values) for factor,values in checks.items()}}

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('recording',type=Path);args=parser.parse_args()
    print(json.dumps(validate(args.recording)))
