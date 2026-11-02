"""Pixel acceptance for the installed Glamayre shader, using captured native preview depth."""
import json
import sys
from pathlib import Path

root = Path(sys.argv[1])
def pixels(case):
    data = (root / case / 'depth-result.rgba').read_bytes()
    assert len(data) == 1152 * 1920 * 4
    return data

def difference(first, second):
    a, b = pixels(first), pixels(second)
    changed = total = maximum = 0
    for i in range(0, len(a), 4):
        delta = [abs(a[i+j] - b[i+j]) for j in range(3)]
        changed += max(delta) > 1
        total += sum(delta)
        maximum = max(maximum, *delta)
        assert a[i+3] == b[i+3], 'Depth calibration changed native alpha'
    return {'pixels_changed_over_one_code': changed, 'mean_rgb_difference': total / (len(a) / 4 * 3), 'maximum_rgb_difference': maximum}

result = {'ao': difference('ao-world', 'ao-preview'), 'il': difference('gi-off', 'gi-on')}
assert result['ao']['pixels_changed_over_one_code'] > 10000, result
assert result['il']['pixels_changed_over_one_code'] > 1000, result
(root / 'pixels.json').write_text(json.dumps(result, indent=2))
print('PASS: installed Glamayre AO and depth-dependent IL respond to native preview geometry; alpha unchanged')
print(json.dumps(result))
