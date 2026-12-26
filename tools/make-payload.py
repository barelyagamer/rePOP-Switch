#!/usr/bin/env python3
"""Fill payload/ for the installer: rePOP.nro plus manifest.json (path, size, SHA-256).

  python3 tools/make-payload.py --nro <the released rePOP.nro> --version <v>

Use the exact file of the GitHub release. No shaders are packed: they are made from the
game's own shaders.bin, so every player's Switch prepares them once from their own copy.
"""
import argparse, hashlib, json, os

ap = argparse.ArgumentParser()
ap.add_argument('--nro', required=True)
ap.add_argument('--version', required=True)
a = ap.parse_args()
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'payload')
os.makedirs(out, exist_ok=True)
data = open(a.nro, 'rb').read()
if data[0x10:0x14] != b'NRO0': raise SystemExit('not an NRO: ' + a.nro)
with open(os.path.join(out, 'rePOP.nro'), 'wb') as f: f.write(data)
files = [{'path': 'rePOP.nro', 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest()}]
with open(os.path.join(out, 'manifest.json'), 'w') as f: json.dump({'version': a.version, 'files': files}, f, indent=1)
print(f"payload: rePOP {a.version}, {len(data) / 1048576:.1f} MB, md5 {hashlib.md5(data).hexdigest()}")
