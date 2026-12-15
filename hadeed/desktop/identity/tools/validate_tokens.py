#!/usr/bin/env python3
"""Validate a DTCG 2025.10 token file: JSON Schema 2020-12, then the checks a schema cannot express:
type inheritance, curly-brace and JSON Pointer reference resolution, reference cycles, the type of
every reference target (also inside composite values), colour component ranges per colour space,
and hex/components agreement for sRGB.
Verification tooling only. Usage: python3 -I tools/validate_tokens.py tokens/c11.tokens.json tokens/c11.tokens.schema.json"""
import json, pathlib, re, sys
from jsonschema import Draft202012Validator

ALIAS = re.compile(r"^\{([^{}]+)\}$")
WEIGHTS = {"thin", "hairline", "extra-light", "ultra-light", "light", "normal", "regular", "book", "medium",
           "semi-bold", "demi-bold", "bold", "extra-bold", "ultra-bold", "black", "heavy", "extra-black", "ultra-black"}
STROKES = {"solid", "dashed", "dotted", "double", "groove", "ridge", "outset", "inset"}
# Component ranges from the DTCG Color Module 2025.10 table. None = unbounded on that side.
UNIT = [(0, 1)] * 3
RANGES = {
    "srgb": UNIT, "srgb-linear": UNIT, "display-p3": UNIT, "a98-rgb": UNIT, "prophoto-rgb": UNIT,
    "rec2020": UNIT, "xyz-d65": UNIT, "xyz-d50": UNIT,
    "hsl": [(0, 360), (0, 100), (0, 100)], "hwb": [(0, 360), (0, 100), (0, 100)],
    "lab": [(0, 100), (None, None), (None, None)], "lch": [(0, 100), (0, None), (0, 360)],
    "oklab": [(0, 1), (None, None), (None, None)], "oklch": [(0, 1), (0, None), (0, 360)],
}
HUE = {"hsl": 0, "hwb": 0, "lch": 2, "oklch": 2}  # hue index: 360 itself is excluded
# Sub-value types of composite tokens; "*" marks an array of that sub-type.
PARTS = {
    "border": {"color": "color", "width": "dimension", "style": "strokeStyle"},
    "transition": {"duration": "duration", "delay": "duration", "timingFunction": "cubicBezier"},
    "shadowLayer": {"color": "color", "offsetX": "dimension", "offsetY": "dimension", "blur": "dimension", "spread": "dimension"},
    "gradientStop": {"color": "color", "position": "number"},
    "typography": {"fontFamily": "fontFamily", "fontSize": "dimension", "fontWeight": "fontWeight",
                   "letterSpacing": "dimension", "lineHeight": "number"},
}
num = lambda v: isinstance(v, (int, float)) and not isinstance(v, bool)
SHAPE = {
    "color": lambda v: isinstance(v, dict) and "colorSpace" in v,
    "dimension": lambda v: isinstance(v, dict) and v.get("unit") in ("px", "rem"),
    "duration": lambda v: isinstance(v, dict) and v.get("unit") in ("ms", "s"),
    "fontFamily": lambda v: isinstance(v, (str, list)),
    "fontWeight": lambda v: num(v) or (isinstance(v, str) and v in WEIGHTS),
    "number": num,
    "cubicBezier": lambda v: isinstance(v, list) and len(v) == 4,
    "strokeStyle": lambda v: (isinstance(v, str) and v in STROKES) or (isinstance(v, dict) and "dashArray" in v),
    "border": lambda v: isinstance(v, dict) and "style" in v,
    "transition": lambda v: isinstance(v, dict) and "timingFunction" in v,
    "shadow": lambda v: (isinstance(v, dict) and "offsetX" in v) or isinstance(v, list),
    "gradient": lambda v: isinstance(v, list),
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

def is_ref(v):
    return (isinstance(v, str) and ALIAS.match(v)) or (isinstance(v, dict) and set(v) == {"$ref"})

def pointer_parts(ptr):
    return [p.replace("~1", "/").replace("~0", "~") for p in ptr[2:].split("/")] if ptr.startswith("#/") else []

class Checker:
    def __init__(self, doc):
        self.doc, self.errs = doc, []
        self.index = {p: (n, t) for p, n, t in tokens(doc)}

    def follow(self, where, v, want, seen):
        """Resolve one reference. Returns (value, ok)."""
        if isinstance(v, str):
            target = ALIAS.match(v).group(1)
            key = "{" + target + "}"
            if key in seen:
                self.errs.append(f"{where}: reference cycle via {key}"); return None, False
            if target not in self.index:
                self.errs.append(f"{where}: alias {key} does not resolve"); return None, False
            node, tt = self.index[target]
            if tt != want:
                self.errs.append(f"{where}: needs {want} but {key} is {tt}"); return None, False
            return self.resolve(where, node["$value"], want, seen | {key}), True
        ptr = v["$ref"]
        if ptr in seen:
            self.errs.append(f"{where}: reference cycle via {ptr}"); return None, False
        node, trail = self.doc, []
        for p in pointer_parts(ptr):
            if isinstance(node, dict) and p in node:
                node = node[p]
            elif isinstance(node, list) and p.isdigit() and int(p) < len(node):
                node = node[int(p)]
            else:
                self.errs.append(f"{where}: $ref {ptr} does not resolve"); return None, False
            trail.append(p)
        if "$value" in trail:  # pointer into a token value: check the owning token's type where it is a whole value
            owner = ".".join(trail[:trail.index("$value")])
            tt = self.index.get(owner, (None, None))[1]
            if trail[-1] == "$value" and tt != want:
                self.errs.append(f"{where}: needs {want} but {ptr} is {tt}"); return None, False
        elif isinstance(node, dict) and "$value" in node:
            self.errs.append(f"{where}: $ref {ptr} points at a token, not a value; use a curly-brace alias"); return None, False
        return self.resolve(where, node, want, seen | {ptr}), True

    def resolve(self, where, v, want, seen):
        while is_ref(v):
            v, ok = self.follow(where, v, want, seen)
            if not ok:
                return None
        return v

    def check(self, where, v, t, seen=frozenset()):
        v = self.resolve(where, v, t, seen)
        if v is None:
            return
        if not SHAPE[t](v):
            self.errs.append(f"{where}: value does not match $type {t}"); return
        if t == "color":
            self.check_color(where, v)
        elif t == "strokeStyle" and isinstance(v, dict):
            for i, part in enumerate(v["dashArray"]):
                self.check(f"{where}.dashArray[{i}]", part, "dimension", seen)
        elif t in ("shadow", "gradient"):
            layer = "shadowLayer" if t == "shadow" else "gradientStop"
            for i, item in enumerate(v if isinstance(v, list) else [v]):
                item = self.resolve(f"{where}[{i}]", item, t, seen)  # an array entry may reference a whole token of the same type
                if isinstance(item, list):
                    self.errs.append(f"{where}[{i}]: reference resolves to an array; entries must be single {layer} objects")
                elif isinstance(item, dict):
                    self.check_parts(f"{where}[{i}]", item, layer, seen)
        elif t in PARTS:
            self.check_parts(where, v, t, seen)

    def check_parts(self, where, v, kind, seen):
        for prop, sub in PARTS[kind].items():
            if prop in v:
                self.check(f"{where}.{prop}", v[prop], sub, seen)

    def check_color(self, where, v):
        space, comps = v["colorSpace"], v.get("components")
        if space not in RANGES or not isinstance(comps, list):
            return  # the schema already reports an unknown space or a missing components array
        for i, (c, (lo, hi)) in enumerate(zip(comps, RANGES[space])):
            if c == "none":
                continue
            if (lo is not None and c < lo) or (hi is not None and c > hi) or (HUE.get(space) == i and c >= 360):
                self.errs.append(f"{where}: component {i} = {c} out of range for {space}")
        if "hex" in v and space == "srgb" and all(num(c) for c in comps):
            h = "#%02X%02X%02X" % tuple(round(c * 255) for c in comps)
            if h != v["hex"].upper():
                self.errs.append(f"{where}: hex {v['hex']} != components {h}")

def main(tok_path, schema_path):
    doc = json.loads(pathlib.Path(tok_path).read_text(encoding="utf-8"))
    schema = json.loads(pathlib.Path(schema_path).read_text(encoding="utf-8"))
    Draft202012Validator.check_schema(schema)
    ck = Checker(doc)
    ck.errs += [f"schema: /{'/'.join(map(str, e.absolute_path))}: {e.message[:120]}"
                for e in Draft202012Validator(schema).iter_errors(doc)]
    for path, (node, t) in ck.index.items():
        if t is None:
            ck.errs.append(f"{path}: no $type on token or any parent group")
        else:
            ck.check(path, node["$value"], t, frozenset({"{" + path + "}"}))
    for e in ck.errs:
        print("FAIL", e)
    print(f"{len(ck.index)} tokens, {len(ck.errs)} errors")
    return 1 if ck.errs else 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2]))
