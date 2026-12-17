"""Prepare the six local action payloads from a verified private bundle."""
import hashlib
import json
from pathlib import Path
import sys

package = Path(sys.argv[1]).resolve()
out = Path(sys.argv[2]).resolve()
out.mkdir(mode=0o700, parents=True, exist_ok=True)
manifest = {}
for line in (package / 'SHA256SUMS').read_text().splitlines():
    digest, filename = line.split(maxsplit=1)
    manifest[Path(filename)] = digest
for op in ('upgrade', 'rollback'):
    filename = Path(op + '-actions.json')
    data = (package / filename).read_bytes()
    if hashlib.sha256(data).hexdigest() != manifest[filename]:
        raise ValueError(f'Checksum failed for {filename}')
    actions = json.loads(data)
    if len(actions) != 3:
        raise ValueError('Expected three actions per batch')
    for i, action in enumerate(actions):
        actor = 'voter.reward' if i == 2 else 'flon'
        method = 'setabi' if i == 1 else 'setcode'
        if (action['account'] != 'flon' or action['name'] != method or
                action['authorization'] != [dict(actor=actor, permission='active')]):
            raise ValueError(f'Unexpected action {op} {i}')
        (out / (op + str(i))).write_bytes(bytes.fromhex(action['data']))
