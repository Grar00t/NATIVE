"""DTCG 2025.10 conformance cases: shapes the spec allows must pass, broken ones must fail.
Run: python3 -I -m unittest discover -s tests"""
import unittest
from test_tokens import run

PX = lambda n: {"value": n, "unit": "px"}
BLACK = {"colorSpace": "srgb", "components": [0, 0, 0], "hex": "#000000"}

def doc(**groups):
    return dict(groups)

VALID = {
    "lowercase hex (Color Example 1)": doc(c={"$type": "color", "pink": {"$value": {"colorSpace": "srgb", "components": [1, 0, 1], "alpha": 1, "hex": "#ff00ff"}}}),
    "none component": doc(c={"$type": "color", "grey": {"$value": {"colorSpace": "oklch", "components": [0.5, 0, "none"]}}}),
    "other colour space": doc(c={"$type": "color", "p3": {"$value": {"colorSpace": "display-p3", "components": [1, 0.5, 0]}}}),
    "fontWeight keyword": doc(w={"$type": "fontWeight", "b": {"$value": "bold"}}),
    "JSON Pointer in typography (7.3.3)": doc(
        base={"$type": "typography", "text": {"$value": {"fontFamily": "Noto Sans", "fontSize": PX(14), "fontWeight": 400, "letterSpacing": PX(0), "lineHeight": 1.5}}},
        h={"$type": "typography", "1": {"$value": {"fontFamily": {"$ref": "#/base/text/$value/fontFamily"}, "fontSize": PX(32), "fontWeight": 700,
                                                     "letterSpacing": PX(0), "lineHeight": {"$ref": "#/base/text/$value/lineHeight"}}}}),
    "JSON Pointer to a whole value": doc(c={"$type": "color", "a": {"$value": BLACK}, "b": {"$value": {"$ref": "#/c/a/$value"}}}),
    "cubicBezier": doc(e={"$type": "cubicBezier", "s": {"$value": [0.2, -0.5, 0, 1.5]}}),
    "strokeStyle keyword and object": doc(s={"$type": "strokeStyle", "a": {"$value": "dashed"}, "b": {"$value": {"dashArray": [PX(4), PX(2)], "lineCap": "round"}}}),
    "border": doc(b={"$type": "border", "x": {"$value": {"color": BLACK, "width": PX(1), "style": "solid"}}}),
    "transition": doc(d={"$type": "duration", "f": {"$value": {"value": 120, "unit": "ms"}}},
                      t={"$type": "transition", "x": {"$value": {"duration": "{d.f}", "delay": {"value": 0, "unit": "ms"}, "timingFunction": [0, 0, 1, 1]}}}),
    "shadow layer, array and inset": doc(s={"$type": "shadow",
        "one": {"$value": {"color": BLACK, "offsetX": PX(0), "offsetY": PX(2), "blur": PX(8), "spread": PX(0)}},
        "two": {"$value": ["{s.one}", {"color": BLACK, "offsetX": PX(0), "offsetY": PX(1), "blur": PX(2), "spread": PX(0), "inset": True}]}}),
    "gradient with number reference": doc(n={"$type": "number", "mid": {"$value": 0.5}},
        g={"$type": "gradient", "x": {"$value": [{"color": BLACK, "position": 0}, {"color": BLACK, "position": "{n.mid}"}]}}),
}

INVALID = {
    "cubicBezier x above 1": (doc(e={"$type": "cubicBezier", "s": {"$value": [1.2, 0, 0, 1]}}), "schema"),
    "bad lineCap": (doc(s={"$type": "strokeStyle", "b": {"$value": {"dashArray": [PX(4)], "lineCap": "flat"}}}), "schema"),
    "unknown fontWeight keyword": (doc(w={"$type": "fontWeight", "b": {"$value": "Bold"}}), "does not match $type fontWeight"),
    "hsl hue 360": (doc(c={"$type": "color", "h": {"$value": {"colorSpace": "hsl", "components": [360, 50, 50]}}}), "out of range"),
    "unknown colour space": (doc(c={"$type": "color", "h": {"$value": {"colorSpace": "cmyk", "components": [0, 0, 0]}}}), "schema"),
    "three-digit hex": (doc(c={"$type": "color", "h": {"$value": {"colorSpace": "srgb", "components": [0, 0, 0], "hex": "#000"}}}), "schema"),
    "dangling pointer": (doc(c={"$type": "color", "b": {"$value": {"$ref": "#/c/nope/$value"}}}), "does not resolve"),
    "pointer to wrong type": (doc(d={"$type": "dimension", "x": {"$value": PX(1)}},
                                  c={"$type": "color", "b": {"$value": {"$ref": "#/d/x/$value"}}}), "needs color"),
    "border colour is a dimension": (doc(d={"$type": "dimension", "x": {"$value": PX(1)}},
                                         b={"$type": "border", "x": {"$value": {"color": "{d.x}", "width": PX(1), "style": "solid"}}}), "needs color"),
    "shadow array references a colour": (doc(c={"$type": "color", "k": {"$value": BLACK}},
                                             s={"$type": "shadow", "x": {"$value": ["{c.k}"]}}), "needs shadow"),
    "shadow missing spread": (doc(s={"$type": "shadow", "x": {"$value": {"color": BLACK, "offsetX": PX(0), "offsetY": PX(0), "blur": PX(0)}}}), "schema"),
    "pointer cycle": (doc(n={"$type": "number", "a": {"$value": {"$ref": "#/n/b/$value"}}, "b": {"$value": {"$ref": "#/n/a/$value"}}}), "cycle"),
}

class Spec(unittest.TestCase):
    def test_valid(self):
        for name, d in VALID.items():
            with self.subTest(name):
                rc, out = run(d)
                self.assertEqual(rc, 0, out)

    def test_invalid(self):
        for name, (d, expect) in INVALID.items():
            with self.subTest(name):
                rc, out = run(d)
                self.assertEqual(rc, 1, out)
                self.assertIn(expect, out)

if __name__ == "__main__":
    unittest.main()
