#!/usr/bin/env python3
"""Validate a DTCG token file: JSON Schema 2020-12, then semantic checks the schema cannot express.
Verification tooling only. Usage: python3 -I tools/validate_tokens.py tokens/c11.tokens.json tokens/c11.tokens.schema.json"""
import json, pathlib, re, sys
from jsonschema import Draft202012Validator

ALIAS = re.compile(r"^\{([^{}]+)\}$")
SHAPE = {
    "color": lambda v: isinstance(v, dict) and "colorSpace" in v,
    "dimension": lambda v: isinstance(v, dict) and v.get("unit") in ("px", "rem"),
    "duration": lambda v: isinstance(v, dict) and v.get("unit") in ("ms", "s"),
    "fontFamily": lambda v: isinstance(v, (str, list)),
    "fontWeight": lambda v: isinstance(v, (int, float)),
    "number": lambda v: isinstance(v, (int, float)),
    "typography": lambda v: isinstance(v, dict) and "fontSize" in v,
}

def tokens(node, path=(), inherited=None):
    t = node.get("$type", inherited)
    if "$value" in node:
        yield ".".join(path), node, t
        return
    for k, v in node.items():
        if not k.startswith("$") and isinstance(v, dict):
            yield from tokens(v, path + (k,), t)

def lookup(doc, dotted):
    node = doc
    for p in dotted.split("."):
        if not isinstance(node, dict) or p not in node:
            return None
        node = node[p]
    return node if isinstance(node, dict) and "$value" in node else None

def main(tok_path, schema_path):
    doc = json.loads(pathlib.Path(tok_path).read_text(encoding="utf-8"))
    schema = json.loads(pathlib.Path(schema_path).read_text(encoding="utf-8"))
    Draft202012Validator.check_schema(schema)
    errs = [f"schema: /{'/'.join(map(str, e.absolute_path))}: {e.message[:120]}"
            for e in Draft202012Validator(schema).iter_errors(doc)]
    index = {p: (n, t) for p, n, t in tokens(doc)}
    for path, (node, t) in index.items():
        if t is None:
            errs.append(f"{path}: no $type on token or any parent group")
            continue
        seen, cur, ct = {path}, node, t
        while isinstance(cur["$value"], str) and ALIAS.match(cur["$value"]):
            target = ALIAS.match(cur["$value"]).group(1)
            if target in seen:
                errs.append(f"{path}: alias cycle via {target}"); break
            seen.add(target)
            hit = lookup(doc, target)
            if hit is None:
                errs.append(f"{path}: alias {{{target}}} does not resolve"); break
            cur, ct = hit, index[target][1]
            if ct != t:
                errs.append(f"{path}: type {t} aliases {target} of type {ct}"); break
        else:
            v = cur["$value"]
            if not SHAPE[t](v):
                errs.append(f"{path}: value does not match $type {t}")
            elif t == "color" and "hex" in v:
                h = "#%02X%02X%02X" % tuple(round(c * 255) for c in v["components"])
                if h != v["hex"]:
                    errs.append(f"{path}: hex {v['hex']} != components {h}")
    for e in errs:
        print("FAIL", e)
    print(f"{len(index)} tokens, {len(errs)} errors")
    return 1 if errs else 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2]))
