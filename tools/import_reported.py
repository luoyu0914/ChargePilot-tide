"""Build a display-only index from an approved, redacted list, never raw reports."""
import json
from pathlib import Path
import re
import sys


def candidates(rows):
    if not isinstance(rows, list) or len(rows) > 3000:
        raise ValueError('expected at most 3000 redacted identities')
    result = set()
    for row in rows:
        if not isinstance(row, dict) or set(row) != {'device', 'model'}:
            raise ValueError('only device and model are accepted')
        device, model = row['device'], row['model']
        if not (isinstance(device, str) and isinstance(model, str) and
                re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.-]{0,62}', device) and '..' not in device and
                model.isprintable() and model.strip() == model and 0 < len(model) <= 80 and
                not re.search(r'[<>@\\]|\d{14,}', model) and
                'unknown' not in (device.lower(), model.lower())):
            raise ValueError('invalid identity')
        result.add((device, model))
    return sorted(result)


if __name__ == '__main__':
    pairs = candidates(json.loads(Path(sys.argv[1]).read_text(encoding='utf-8')))
    target = Path(__file__).resolve().parents[1] / 'module/webroot/reported.js'
    target.write_text('window.tideCandidates = ' + json.dumps(pairs) + ';\n', encoding='ascii')
