"""Run: python3 -I -m unittest discover -s tests  (from the repo root)"""
import copy, io, json, os, pathlib, subprocess, sys, tempfile, unittest
from contextlib import redirect_stdout

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import validate_tokens as V  # noqa: E402

TOK = os.path.join(ROOT, "tokens", "c11.tokens.json")
SCH = os.path.join(ROOT, "tokens", "c11.tokens.schema.json")
BASE = json.loads(pathlib.Path(TOK).read_text(encoding="utf-8"))

def run(doc):
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False, encoding="utf-8") as f:
        json.dump(doc, f)
    out = io.StringIO()
    with redirect_stdout(out):
        rc = V.main(f.name, SCH)
    os.unlink(f.name)
    return rc, out.getvalue()

class Valid(unittest.TestCase):
    def test_shipped_file_passes(self):
        rc, out = run(BASE)
        self.assertEqual(rc, 0, out)

    def test_contrast_passes(self):
        r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "contrast.py"), TOK], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout)

    def test_arabic_letter_spacing_is_zero(self):
        # IDENTITY.md section 7: any non-zero letterSpacing breaks Arabic joins.
        for name, tok in BASE["typography"].items():
            if name.startswith("$"):
                continue
            with self.subTest(name):
                self.assertEqual(tok["$value"]["letterSpacing"]["value"], 0)

class Invalid(unittest.TestCase):
    def mutate(self, fn, expect):
        d = copy.deepcopy(BASE); fn(d)
        rc, out = run(d)
        self.assertEqual(rc, 1, out)
        self.assertIn(expect, out)

    def test_string_colour_rejected(self):
        self.mutate(lambda d: d["color"]["primitive"]["ember"]["500"].update({"$value": "#FA7A0A"}), "does not match $type color")

    def test_bad_unit_rejected(self):
        self.mutate(lambda d: d["space"]["1"].update({"$value": {"value": 4, "unit": "pt"}}), "schema")

    def test_dangling_alias(self):
        self.mutate(lambda d: d["color"]["theme"]["dark"]["text"].update({"$value": "{color.primitive.nope.1}"}), "does not resolve")

    def test_alias_cycle(self):
        def f(d):
            d["color"]["theme"]["dark"]["text"]["$value"] = "{color.theme.dark.textMuted}"
            d["color"]["theme"]["dark"]["textMuted"]["$value"] = "{color.theme.dark.text}"
        self.mutate(f, "cycle")

    def test_hex_component_mismatch(self):
        self.mutate(lambda d: d["color"]["primitive"]["ember"]["500"]["$value"].update({"hex": "#000000"}), "!= components")

    def test_cross_type_alias(self):
        self.mutate(lambda d: d["space"]["1"].update({"$value": "{color.primitive.ember.500}"}), "needs dimension")

    def test_dotted_name_rejected(self):
        self.mutate(lambda d: d["space"].update({"1.5": {"$value": {"value": 6, "unit": "px"}}}), "schema")

if __name__ == "__main__":
    unittest.main()
