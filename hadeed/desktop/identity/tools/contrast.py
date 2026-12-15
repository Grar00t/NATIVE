#!/usr/bin/env python3
"""WCAG 2.x contrast check for every text/background pair declared in the token file.
Verification tooling only; not shipped in the OS. Usage: python3 -I tools/contrast.py tokens/c11.tokens.json"""
import json, pathlib, sys

def lin(c):
    c /= 255
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4

def lum(hexv):
    h = hexv.lstrip('#')
    r, g, b = (int(h[i:i+2], 16) for i in (0, 2, 4))
    return 0.2126*lin(r) + 0.7152*lin(g) + 0.0722*lin(b)

def ratio(a, b):
    la, lb = sorted((lum(a), lum(b)), reverse=True)
    return (la + 0.05) / (lb + 0.05)

def resolve(doc, ref):
    node = doc
    for p in ref.strip('{}').split('.'):
        node = node[p]
    v = node['$value']
    return resolve(doc, v) if isinstance(v, str) and v.startswith('{') else v['hex']

doc = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
pairs = doc['$extensions']['sa.c11.contrastPairs']
fail = 0
for p in pairs:
    r = ratio(resolve(doc, p['fg']), resolve(doc, p['bg']))
    need = p['min']
    ok = r >= need
    fail += not ok
    print(f"{'PASS' if ok else 'FAIL'}  {r:5.2f}:1  need {need}:1  {p['fg']} on {p['bg']}  ({p['use']})")
print(f"\n{len(pairs)-fail}/{len(pairs)} pairs pass")
sys.exit(1 if fail else 0)
